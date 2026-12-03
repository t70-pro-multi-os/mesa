/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_POLY_H
#define PAN_POLY_H

#include "poly/nir/poly_nir.h"

struct panfrost_context;
struct panfrost_compiled_shader;
struct panfrost_uncompiled_shader;

/*
 * Geometry shaders
 * ================
 *
 * The hardware has nothing between the vertex stage and the rasterizer, so
 * geometry shaders are emulated with the lowering of src/poly, as the PanVK
 * and Asahi drivers do:
 *
 *  - the vertex shader runs as a compute job (the "compute" variant of the
 *    vertex shader, struct panfrost_vs_key::compute) and writes its outputs
 *    to memory;
 *  - the geometry shader runs as a compute job (main variant) that writes the
 *    index buffer of the primitives it emits when their topology is not
 *    known at compile time;
 *  - the rasterization variant of the geometry shader is the hardware vertex
 *    stage of the draw: it re-runs the geometry shader for each output
 *    vertex, and only keeps the vertex it is invoked for.
 *
 * The count and pre-GS variants count what the geometry shader emits, for
 * transform feedback and queries.
 *
 * Each variant is a shader of its own (struct panfrost_uncompiled_shader),
 * made when the geometry shader CSO is created. The rasterization variant is
 * a vertex shader with its own varying layout, which the fragment shader is
 * linked against; it has variants keyed like any vertex shader. The compute
 * variants are compiled once.
 */

enum panfrost_gs_variant {
   PANFROST_GS_VARIANT_MAIN,
   PANFROST_GS_VARIANT_COUNT,
   PANFROST_GS_VARIANT_PRE,
   PANFROST_GS_NUM_COMPUTE_VARIANTS,
};

struct panfrost_gs_shader {
   /* What poly_nir_lower_gs() found out about the shader: output primitive,
    * shape of the rasterization draw, static topology. */
   struct poly_gs_info info;

   /* The rasterization variant, a vertex shader. */
   struct panfrost_uncompiled_shader *rast;

   /* The compute variants, NULL when poly_nir_lower_gs() didn't make one. */
   struct panfrost_uncompiled_shader *cs[PANFROST_GS_NUM_COMPUTE_VARIANTS];
};

/* The compiled compute variant of a geometry shader, NULL if there is none. */
struct panfrost_compiled_shader *
panfrost_gs_compute_variant(const struct panfrost_gs_shader *gs,
                            enum panfrost_gs_variant variant);

#endif
