/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "nir_builder.h"

#include "panvk_clip_distance.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_draw.h"
#include "panvk_device.h"
#include "panvk_meta.h"
#include "panvk_shader.h"

/* The clip and cull distances of a stage share one compact array, clip
 * distances first, that starts at VARYING_SLOT_CLIP_DIST0. Return the one of
 * a fragment shader, with room for count distances. */
static nir_variable *
get_distance_var(nir_shader *nir, unsigned count)
{
   nir_variable *var = nir_find_variable_with_location(
      nir, nir_var_shader_in, VARYING_SLOT_CLIP_DIST0);

   if (!var) {
      var = nir_variable_create(
         nir, nir_var_shader_in,
         glsl_array_type(glsl_float_type(), count, sizeof(float)),
         "clip_distances");
      var->data.location = VARYING_SLOT_CLIP_DIST0;
      var->data.compact = true;
      return var;
   }

   assert(var->data.compact && var->data.location_frac == 0);

   if (glsl_get_length(var->type) >= count)
      return var;

   /* The shader reads fewer distances than there are to test. */
   var->type = glsl_array_type(glsl_float_type(), count,
                               glsl_get_explicit_stride(var->type));

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_deref)
               continue;

            nir_deref_instr *deref = nir_instr_as_deref(instr);
            if (deref->deref_type == nir_deref_type_var && deref->var == var)
               deref->type = var->type;
         }
      }
   }

   return var;
}

/* Whether one of the distances [first, first + count) is negative at a
 * sample, or where the shader interpolates its inputs if sample is NULL.
 * mask, if any, tells which of the eight distances are tested. */
static nir_def *
any_negative(nir_builder *b, nir_variable *var, unsigned first, unsigned count,
             nir_def *mask, nir_def *sample)
{
   nir_def *clipped = NULL;

   for (unsigned i = first; i < first + count; i++) {
      nir_deref_instr *deref =
         nir_build_deref_array_imm(b, nir_build_deref_var(b, var), i);
      nir_def *distance =
         sample ? nir_interp_deref_at_sample(b, 1, 32, &deref->def, sample)
                : nir_load_deref(b, deref);
      nir_def *negative = nir_flt_imm(b, distance, 0.0);

      if (mask) {
         negative = nir_iand(b, negative,
                             nir_test_mask(b, mask, BITFIELD_BIT(i)));
      }

      clipped = clipped ? nir_ior(b, clipped, negative) : negative;
   }

   return clipped;
}

/* Whether the fragment is outside of one of the count half-spaces at a
 * sample. With a mask, a varying slot is only loaded if the mask has a bit of
 * that slot, as the vertex stage doesn't write the slot otherwise. */
static nir_def *
clipped_at(nir_builder *b, nir_variable *var, unsigned count, nir_def *mask,
           nir_def *sample)
{
   nir_def *no = nir_imm_false(b);
   nir_def *clipped = no;

   for (unsigned first = 0; first < count; first += 4) {
      const unsigned in_slot = MIN2(count - first, 4);

      if (mask)
         nir_push_if(b, nir_test_mask(b, mask, BITFIELD_RANGE(first, 4)));

      nir_def *slot = any_negative(b, var, first, in_slot, mask, sample);

      if (mask) {
         nir_pop_if(b, NULL);
         slot = nir_if_phi(b, slot, no);
      }

      clipped = nir_ior(b, clipped, slot);
   }

   return clipped;
}

/* The samples of the fragment that are inside of all the half-spaces, one
 * bit each. Only the samples the rasterizer covers are looked at, the bits
 * of the others don't matter. */
static nir_def *
unclipped_samples(nir_builder *b, nir_variable *var, unsigned count,
                  nir_def *mask)
{
   nir_variable *keep =
      nir_local_variable_create(b->impl, glsl_uint_type(), "clip_keep");
   nir_variable *left =
      nir_local_variable_create(b->impl, glsl_uint_type(), "clip_left");

   nir_store_var(b, keep, nir_imm_int(b, ~0), 1);

   if (mask)
      nir_push_if(b, nir_ine_imm(b, mask, 0));

   nir_store_var(b, left, nir_load_sample_mask_in(b), 1);

   nir_push_loop(b);
   {
      nir_def *samples = nir_load_var(b, left);

      nir_break_if(b, nir_ieq_imm(b, samples, 0));

      nir_def *sample = nir_find_lsb(b, samples);
      nir_def *others = nir_inot(b, nir_ishl(b, nir_imm_int(b, 1), sample));

      nir_store_var(b, left, nir_iand(b, samples, others), 1);

      nir_push_if(b, clipped_at(b, var, count, mask, sample));
      nir_store_var(b, keep, nir_iand(b, nir_load_var(b, keep), others), 1);
      nir_pop_if(b, NULL);
   }
   nir_pop_loop(b, NULL);

   if (mask)
      nir_pop_if(b, NULL);

   return nir_load_var(b, keep);
}

struct fs_kills {
   const nir_variable *sample_mask;
   bool discards;
   bool writes_sample_mask;
};

static bool
gather_kills(UNUSED nir_builder *b, nir_instr *instr, void *data)
{
   struct fs_kills *kills = data;

   if (instr->type == nir_instr_type_deref) {
      const nir_deref_instr *deref = nir_instr_as_deref(instr);

      if (deref->deref_type == nir_deref_type_var &&
          deref->var == kills->sample_mask)
         kills->writes_sample_mask = true;

      return false;
   }

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   switch (nir_instr_as_intrinsic(instr)->intrinsic) {
   case nir_intrinsic_terminate:
   case nir_intrinsic_terminate_if:
   case nir_intrinsic_demote:
   case nir_intrinsic_demote_if:
      kills->discards = true;
      break;
   default:
      break;
   }

   return false;
}

struct restrict_sample_mask {
   const nir_variable *var;
   nir_def *keep;
};

/* The sample mask is an array of one word. */
static nir_deref_instr *
sample_mask_word(nir_builder *b, nir_deref_instr *deref)
{
   return glsl_type_is_array(deref->type)
             ? nir_build_deref_array_imm(b, deref, 0)
             : deref;
}

static bool
restrict_sample_mask_write(nir_builder *b, nir_intrinsic_instr *intr,
                           void *data)
{
   const struct restrict_sample_mask *state = data;

   if (intr->intrinsic != nir_intrinsic_store_deref &&
       intr->intrinsic != nir_intrinsic_copy_deref)
      return false;

   nir_deref_instr *dst = nir_src_as_deref(intr->src[0]);
   if (nir_deref_instr_get_variable(dst) != state->var)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   if (intr->intrinsic == nir_intrinsic_store_deref) {
      nir_src_rewrite(&intr->src[1],
                      nir_iand(b, intr->src[1].ssa, state->keep));
      return true;
   }

   nir_deref_instr *src = nir_src_as_deref(intr->src[1]);
   nir_def *value = nir_load_deref(b, sample_mask_word(b, src));

   nir_store_deref(b, sample_mask_word(b, dst),
                   nir_iand(b, value, state->keep), 1);
   nir_instr_remove(&intr->instr);
   return true;
}

/* Remove the samples that are not in keep from the sample mask the shader
 * outputs. var is the output of the shader if it has one, which it writes
 * if own is set. */
static void
restrict_sample_mask(nir_shader *nir, nir_variable *var, bool own,
                     nir_def *keep)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);

   if (own) {
      struct restrict_sample_mask state = {.var = var, .keep = keep};

      nir_function_intrinsics_pass(impl, restrict_sample_mask_write,
                                   nir_metadata_control_flow, &state);
      return;
   }

   if (!var) {
      var = nir_variable_create(nir, nir_var_shader_out,
                                glsl_array_type(glsl_int_type(), 1, 0),
                                "clip_sample_mask");
      var->data.location = FRAG_RESULT_SAMPLE_MASK;
   }

   nir_builder b = nir_builder_at(nir_after_impl(impl));

   nir_store_deref(&b, sample_mask_word(&b, nir_build_deref_var(&b, var)),
                   keep, 1);
   nir->info.outputs_written |= BITFIELD64_BIT(FRAG_RESULT_SAMPLE_MASK);
}

bool
panvk_per_arch(nir_lower_fs_clip_distance)(nir_shader *nir, unsigned count,
                                           bool single_sample, bool *only_kill)
{
   assert(nir->info.stage == MESA_SHADER_FRAGMENT);

   *only_kill = false;

   if (!count)
      return false;

   struct fs_kills kills = {
      .sample_mask = nir_find_variable_with_location(
         nir, nir_var_shader_out, FRAG_RESULT_SAMPLE_MASK),
   };
   nir_shader_instructions_pass(nir, gather_kills, nir_metadata_all, &kills);
   *only_kill = !kills.discards && !kills.writes_sample_mask;

   const bool dynamic = count == PANVK_FS_CLIP_DISTANCES_DYNAMIC;
   if (dynamic)
      count = PANVK_MAX_CLIP_DISTANCES;

   assert(count <= PANVK_MAX_CLIP_DISTANCES);

   nir_variable *var = get_distance_var(nir, count);
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *mask =
      dynamic ? load_sysval(&b, graphics, 32, fs.clip_distance_mask) : NULL;

   if (single_sample) {
      /* The fragment is its only sample. */
      nir_discard_if(&b, clipped_at(&b, var, count, mask, NULL));
      nir->info.fs.uses_discard = true;
   } else if (nir->info.fs.uses_sample_shading) {
      /* The shader runs for each sample, and a discard only takes the
       * sample it runs for. */
      nir_discard_if(&b,
                     clipped_at(&b, var, count, mask, nir_load_sample_id(&b)));
      nir->info.fs.uses_discard = true;
   } else {
      /* A clip distance is an edge of the primitive like any other: each
       * sample is inside or outside of it on its own. */
      nir_def *keep = unclipped_samples(&b, var, count, mask);

      restrict_sample_mask(nir, (nir_variable *)kills.sample_mask,
                           kills.writes_sample_mask, keep);
   }

   nir->info.inputs_read |= VARYING_BIT_CLIP_DIST0;
   if (count > 4)
      nir->info.inputs_read |= VARYING_BIT_CLIP_DIST1;

   return nir_progress(true, impl, nir_metadata_none);
}

bool
panvk_per_arch(jm_clip_distance_active)(
   const struct panvk_shader_variant *hw_vs,
   const struct panvk_shader_variant *fs)
{
   return fs && fs->fs.clip_distances && hw_vs->vs.clip_distance_count > 0;
}

static VkResult
get_clip_distance_fs(struct panvk_device *dev, struct panvk_shader **shader_out)
{
   const enum panvk_meta_object_key_type key =
      PANVK_META_OBJECT_KEY_CLIP_DISTANCE_FS;

   VkShaderEXT handle = (VkShaderEXT)vk_meta_lookup_object(
      &dev->meta, VK_OBJECT_TYPE_SHADER_EXT, &key, sizeof(key));

   if (handle == VK_NULL_HANDLE) {
      struct panvk_shader *shader;
      VkResult result =
         panvk_per_arch(create_clip_distance_fs)(dev, &shader);
      if (result != VK_SUCCESS)
         return result;

      handle = (VkShaderEXT)vk_meta_cache_object(
         &dev->vk, &dev->meta, &key, sizeof(key), VK_OBJECT_TYPE_SHADER_EXT,
         (uint64_t)vk_shader_to_handle(&shader->vk));
   }

   *shader_out =
      container_of(vk_shader_from_handle(handle), struct panvk_shader, vk);
   return VK_SUCCESS;
}

VkResult
panvk_per_arch(jm_clip_distance_bind_fs)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *hw_vs)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);
   struct panvk_cmd_graphics_state *gfx = &cmdbuf->state.gfx;
   const bool wanted = hw_vs->vs.clip_distance_count > 0;
   struct panvk_shader *fs = NULL;

   if (gfx->fs.shader) {
      /* A fragment shader of the application clips by itself. */
      if (!panvk_shader_only_variant(gfx->fs.shader)->fs.clip_distances_only)
         return VK_SUCCESS;

      if (wanted)
         return VK_SUCCESS;
   } else {
      if (!wanted)
         return VK_SUCCESS;

      VkResult result = get_clip_distance_fs(dev, &fs);
      if (result != VK_SUCCESS)
         return vk_command_buffer_set_error(&cmdbuf->vk, result);
   }

   gfx->fs.shader = fs;
   gfx_state_set_dirty(cmdbuf, FS);
   gfx_state_set_dirty(cmdbuf, FS_PUSH_UNIFORMS);
   return VK_SUCCESS;
}
