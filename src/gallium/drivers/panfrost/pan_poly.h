/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_POLY_H
#define PAN_POLY_H

#include "pipe/p_state.h"
#include "poly/nir/poly_nir.h"
#include "poly/geometry.h"
#include "poly/tessellator.h"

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
 * transform feedback and queries. The pre-GS variant also clamps what gets
 * captured to the room left in the transform feedback buffers, and advances
 * the offsets the GPU keeps in them (panfrost_streamout_target::offset_rsrc).
 * The transform feedback variant then runs the geometry shader once more for
 * each vertex of the rasterized draw, and stores what is captured of the
 * vertices that fit.
 *
 * Each variant is a shader of its own (struct panfrost_uncompiled_shader),
 * made when the geometry shader CSO is created. The rasterization variant is
 * a vertex shader with its own varying layout, which the fragment shader is
 * linked against; it has variants keyed like any vertex shader. The compute
 * variants are compiled once.
 *
 * Transform feedback of a vertex shader
 * =====================================
 *
 * While geometry shaders are exposed, the offsets in the transform feedback
 * buffers live on the GPU, and the vertex shader captures through the same
 * machinery, as PanVK does on v9: a geometry shader that passes the outputs
 * of the vertex shader through (poly_nir_passthrough_gs()) is made for each
 * decomposed primitive type the vertex shader is drawn with, and only its
 * pre-GS and transform feedback variants run, after a compute variant of
 * the vertex shader that writes the outputs transform feedback reads. That
 * handles indexed draws, strips and primitive restart, and stops at the end
 * of the buffers. The draw itself is the usual hardware draw of the vertex
 * shader.
 */

enum panfrost_gs_variant {
   PANFROST_GS_VARIANT_MAIN,
   PANFROST_GS_VARIANT_COUNT,
   PANFROST_GS_VARIANT_PRE,
   PANFROST_GS_VARIANT_XFB,
   PANFROST_GS_NUM_COMPUTE_VARIANTS,
};

struct panfrost_gs_shader {
   /* What poly_nir_lower_gs() found out about the shader: output primitive,
    * shape of the rasterization draw, static topology. */
   struct poly_gs_info info;

   /* The rasterization variant, a vertex shader. */
   struct panfrost_uncompiled_shader *rast;

   /* The generic varying the rasterization variant also writes gl_Layer to,
    * 0 if it doesn't write gl_Layer. The vertex packets hold gl_Layer as an
    * 8-bit attribute (hw_varying_slots in pan_nir_collect_varyings.c), and
    * fragment shaders read the 32-bit value the geometry shader wrote. */
   uint8_t layer_varying;

   /* The compute variants, NULL when poly_nir_lower_gs() didn't make one. */
   struct panfrost_uncompiled_shader *cs[PANFROST_GS_NUM_COMPUTE_VARIANTS];
};

/*
 * Tessellation shaders
 * ====================
 *
 * The hardware has no tessellator either. Tessellation is emulated with the
 * same lowering, as PanVK does on v9:
 *
 *  - the vertex shader runs as its compute variant, as in front of a
 *    geometry shader;
 *  - the tessellation control shader runs as a compute job with one
 *    workgroup per patch and instance, and one invocation per vertex of the
 *    output patch (poly_nir_lower_tcs()), and writes its outputs to memory;
 *  - the tessellator kernels of libpan (panlib_tess_*) turn the tessellation
 *    levels into domain points and indices, in the poly heap of the context;
 *  - the hardware variant of the tessellation evaluation shader is the
 *    vertex shader of the indexed draws the tessellator generates
 *    (poly_nir_lower_tes()): the index names the patch and the domain point,
 *    which is where it fetches the tessellation coordinate and the outputs of
 *    the control shader from.
 *
 * Each variant is a shader of its own, made when the CSO is created. The
 * hardware variant of the evaluation shader is a vertex shader with its own
 * varying layout, which the fragment shader is linked against. The control
 * shader variant is compiled once.
 */
struct panfrost_tess_shader {
   /* What the tessellator needs to know. In OpenGL, the evaluation shader
    * gives the domain, the spacing, the winding and the point mode, the
    * control shader the size of the output patch. */
   enum tess_primitive_mode mode;
   enum gl_tess_spacing spacing;
   bool ccw;
   bool point_mode;

   /* Control shaders: the layout of the outputs, see struct
    * poly_tess_params. */
   unsigned output_patch_size;
   unsigned nr_patch_outputs;
   unsigned output_stride;
   uint64_t per_vertex_outputs;

   /* The compute variant of a control shader, the hardware variant (a
    * vertex shader) of an evaluation shader. An evaluation shader linked
    * with a geometry shader has none. */
   struct panfrost_uncompiled_shader *variant;
};

/* The primitives the tessellator generates */
static inline enum mesa_prim
panfrost_tess_output_prim(const struct panfrost_tess_shader *tcs,
                          const struct panfrost_tess_shader *tes)
{
   if (tcs->point_mode || tes->point_mode)
      return MESA_PRIM_POINTS;
   else if (MAX2(tcs->mode, tes->mode) == TESS_PRIMITIVE_ISOLINES)
      return MESA_PRIM_LINES;
   else
      return MESA_PRIM_TRIANGLES;
}

/* One tessellated draw of the application, on its way through the job chain
 * (pan_jm_tess.c). */
struct panfrost_tess_draw {
   /* The draw of the application */
   const struct pipe_draw_info *info;
   const struct pipe_draw_start_count_bias *draw;

   /* What the tessellator generates */
   enum tess_primitive_mode mode;
   enum mesa_prim out_prim;

   /* Size of the output patch, the workgroup size of the control shader */
   unsigned output_patch_size;

   /* The primitives the tessellator generates are counted for a
    * PIPE_QUERY_PRIMITIVES_GENERATED query, in its 64-bit counter at
    * prims_generated. */
   bool count_prims;
   uint64_t prims_generated;

   /* How many draws the tessellator generates, see panlib_tess_prefix_sum */
   uint32_t draw_count;

   /* Vertex parameters of the compute variant of the vertex shader, and the
    * tessellation parameters of the first generated draw, and their GPU
    * copies. The parameters of the other draws follow the first. */
   struct poly_vertex_params vp;
   struct poly_tess_params tp;
   uint64_t vp_addr;
   uint64_t tp_addr;

   /* The draw_count commands the prefix sum kernel writes,
    * VkDrawIndexedIndirectCommand */
   uint64_t out_draws;

   /* The poly heap, where the indices and domain points go */
   uint64_t heap_base;
   uint32_t heap_size;
};

/* One draw of the application with a geometry shader bound, on its way
 * through the job chain (pan_jm_poly.c). */
struct panfrost_poly_draw {
   /* The draw of the application */
   const struct pipe_draw_info *info;
   const struct pipe_draw_start_count_bias *draw;

   const struct panfrost_gs_shader *gs;

   /* The stage whose resources the compute variants of the geometry shader
    * use: the geometry stage, or the vertex stage for the geometry shader
    * that captures the transform feedback of a vertex shader, which uses
    * none. */
   mesa_shader_stage gs_stage;

   /* For the transform feedback of a vertex shader, its compute variant.
    * Otherwise the compute variant of the vertex shader is the vertex
    * stage of the draw. */
   struct panfrost_compiled_shader *capture_vs;

   /* The GPU fills the vertex and geometry parameters and sizes the jobs of
    * the draw: primitive restart is unrolled first. */
   bool gpu_params;

   /* With gpu_params, the memory the GPU allocates the buffers of the draw
    * from: the GPU address of its struct poly_heap, and its base and size,
    * which cover the worst case. */
   uint64_t heap;
   uint64_t heap_base;
   uint32_t heap_size;

   /* The primitives the geometry shader emits are counted for a
    * PIPE_QUERY_PRIMITIVES_GENERATED query. */
   bool count_prims;

   /* What the geometry shader emits is captured to the stream output
    * targets, and the primitives written are counted for a
    * PIPE_QUERY_PRIMITIVES_EMITTED query when count_emitted is set. */
   bool xfb;
   bool count_emitted;

   /* The count and pre-GS variants run, for count_prims or xfb */
   bool pre_gs;

   /* Vertex and geometry parameters of the draw, and their GPU copies, which
    * the sysvals of the emulated stages point to. */
   struct poly_vertex_params vp;
   struct poly_geometry_params gp;
   uint64_t vp_addr;
   uint64_t gp_addr;

   /* The draw that gets rasterized: what the rasterization variant of the
    * geometry shader runs on. */
   struct pipe_draw_info rast_info;
   struct pipe_draw_start_count_bias rast_draw;
   uint64_t rast_indices;

   /* Index buffer of the rasterized draw, and its size in indices, which
    * the GPU-written command indexes into with gpu_params. */
   uint64_t rast_index_buffer;
   uint32_t rast_index_range_el;
};

/* The compiled compute variant of a geometry shader, NULL if there is none. */
struct panfrost_compiled_shader *
panfrost_gs_compute_variant(const struct panfrost_gs_shader *gs,
                            enum panfrost_gs_variant variant);

/* For a vertex shader that captures transform feedback, the geometry shader
 * that captures it for draws whose primitive type decomposes into prim,
 * made on first use, and the compute variant of the vertex shader that runs
 * in front of it. NULL if the vertex shader doesn't capture that way, or
 * if the geometry shader can't be made. */
const struct panfrost_gs_shader *
panfrost_xfb_gs(struct panfrost_context *ctx,
                struct panfrost_uncompiled_shader *vs, enum mesa_prim prim);

struct panfrost_compiled_shader *
panfrost_xfb_vs_variant(struct panfrost_uncompiled_shader *vs);

/* Whether the draws with the geometry shader of the context are queued once
 * per layer of the framebuffer, each keeping the primitives of its layer
 * (panfrost_vs_key::layer_filter): the geometry shader writes gl_Layer and
 * the framebuffer is layered. */
bool panfrost_gs_layer_filter(struct panfrost_context *ctx);

#endif
