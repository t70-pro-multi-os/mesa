/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "glsl_types.h"
#include "nir_builder.h"
#include "poly_nir.h"

/* Check how the passthrough geometry shader addresses the clip and cull
 * distances: every load and store must name the slot the distances are in,
 * the way the compiler options ask for, and carry the components of that
 * slot. */
static bool
check_distances(bool compact_arrays, unsigned clip_count, unsigned cull_count)
{
   const nir_shader_compiler_options options = {
      .compact_arrays = compact_arrays,
   };
   const unsigned distances = clip_count + cull_count;
   const unsigned slots = DIV_ROUND_UP(distances, 4);
   struct poly_passthrough_gs_key key = {
      .prim = MESA_PRIM_TRIANGLES,
      .clip_distance_array_size = clip_count,
      .cull_distance_array_size = cull_count,
      .outputs = VARYING_BIT_POS | VARYING_BIT_CLIP_DIST0,
      .output_types = {
         [VARYING_SLOT_POS] = nir_type_float32,
         [VARYING_SLOT_CLIP_DIST0] = nir_type_float32,
         [VARYING_SLOT_CLIP_DIST1] = nir_type_float32,
      },
      .output_components = {
         [VARYING_SLOT_POS] = 4,
      },
   };

   if (slots == 2)
      key.outputs |= VARYING_BIT_CLIP_DIST1;

   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_GEOMETRY,
                                                  &options, "distances");
   poly_nir_passthrough_gs(&b, &key);

   unsigned loaded[2] = {0}, stored[2] = {0};
   bool valid = true;

   nir_foreach_block(block, nir_shader_get_entrypoint(b.shader)) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         const bool load =
            intr->intrinsic == nir_intrinsic_load_per_vertex_input;

         if (!load && intr->intrinsic != nir_intrinsic_store_output)
            continue;

         const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
         const unsigned offset = nir_src_as_uint(intr->src[1]);

         if (sem.location == VARYING_SLOT_POS)
            continue;

         /* The slot the instruction reaches, and how it must say so. */
         const unsigned slot =
            sem.location + offset - VARYING_SLOT_CLIP_DIST0;

         if (slot >= slots) {
            valid = false;
            continue;
         }

         if (compact_arrays) {
            valid &= sem.location == VARYING_SLOT_CLIP_DIST0 &&
                     sem.num_slots == distances;
         } else {
            valid &= offset == 0 && sem.num_slots == 1;
         }

         const unsigned comps = MIN2(distances - 4 * slot, 4);

         if (load) {
            valid &= intr->def.num_components == comps;
            loaded[slot]++;
         } else {
            valid &= nir_intrinsic_component(intr) < comps;
            stored[slot]++;
         }
      }
   }

   /* One load per vertex and slot, one store per vertex and distance. */
   for (unsigned slot = 0; slot < 2; slot++) {
      const unsigned comps =
         slot < slots ? MIN2(distances - 4 * slot, 4) : 0;

      valid &= loaded[slot] == (comps ? 3 : 0);
      valid &= stored[slot] == 3 * comps;
   }

   ralloc_free(b.shader);
   return valid;
}

int
main(void)
{
   static const struct {
      unsigned clip, cull;
   } cases[] = {
      {1, 0}, {4, 0}, {5, 0}, {8, 0}, {0, 3}, {3, 3}, {2, 6},
   };
   bool valid = true;

   glsl_type_singleton_init_or_ref();

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      valid &= check_distances(false, cases[i].clip, cases[i].cull);
      valid &= check_distances(true, cases[i].clip, cases[i].cull);
   }

   glsl_type_singleton_decref();
   return valid ? 0 : 1;
}
