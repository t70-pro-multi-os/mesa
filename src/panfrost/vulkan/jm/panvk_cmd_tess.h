/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_TESS_H
#define PANVK_CMD_TESS_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#if PAN_ARCH != 9
#error "Only Valhall GPUs with a JM frontend emulate stages with job chains"
#endif

#include "panvk_cmd_buffer.h"
#include "panvk_shader.h"

/*
 * Tessellation on the Job Manager (v9)
 * ====================================
 *
 * The hardware has no tessellation stage. It is emulated with src/poly, the
 * way Honeykrisp does it (hk_launch_tess() in src/asahi/vulkan/hk_cmd_draw.c):
 * the vertex shader and the tessellation control shader run as compute jobs
 * that write their outputs to memory, the tessellator of src/poly runs as
 * compute jobs too and turns the tessellation levels into domain points and
 * indices in the poly heap, and the tessellation evaluation shader is the
 * hardware vertex stage of the indexed draws the tessellator generates. The
 * index of a vertex names its patch and its place in the patch, which is how
 * the evaluation shader finds its tessellation coordinate and the outputs of
 * the control shader.
 *
 * These are stages of the poly chain (jm/panvk_cmd_poly.h), which is what a
 * draw goes through when tessellation shaders are bound:
 *
 *    direct draw:
 *
 *       heap reset       WRITE_VALUE, d1 = last draw of the batch
 *       SW VS            COMPUTE, one workgroup per vertex and instance
 *       TCS              COMPUTE, one workgroup per patch and instance, one
 *                        thread per vertex of the output patch
 *       count            COMPUTE panlib_tess_<domain>, one workgroup per
 *                        patch: the number of indices of each patch
 *       prefix sum       COMPUTE panlib_tess_prefix_sum: where the indices
 *                        of each patch go, the index buffer, and the draws
 *       tessellate       COMPUTE panlib_tess_<domain> again: the domain
 *                        points and the indices
 *       [count prims]    COMPUTE panlib_tess_count_prims with a job
 *                        barrier, when a query counts the primitives the
 *                        tessellator generates and no geometry shader
 *                        follows
 *       draws            for each generated draw:
 *                        COMPUTE panlib_draw_indirect_array_helper (SP),
 *                        d1 = the last compute job of the chain
 *                        (tessellate, or the job that counts the
 *                        primitives), reading an element of
 *                        poly_tess_params::out_draws
 *                        MALLOC_VERTEX per layer, d1 = helper
 *
 *    indirect draw:
 *
 *       heap reset, [draw count], [VS parameters] as in a geometry shader
 *       chain
 *       setup            COMPUTE panlib_tess_setup_indirect_jm (SP): sizes
 *                        the draw, takes the buffers of the stages from the
 *                        heap, patches the five compute jobs below
 *       SW VS, TCS, count, prefix sum, tessellate
 *                        as above, all with d1 = setup, all but the last SP
 *       [count prims], draws
 *                        as above
 *
 *    with a geometry shader, each generated draw becomes the input of its
 *    stages instead, which are those of an indirect draw in
 *    jm/panvk_cmd_poly.h with the evaluation shader as their vertex shader:
 *
 *       GS setup         COMPUTE panlib_tess_gs_setup_jm (SP), reading an
 *                        element of poly_tess_params::out_draws
 *       SW TES           COMPUTE (SP), d1 = GS setup, one workgroup per
 *                        index of the generated draw
 *       [pre-GS], GS main, [XFB], [query counters], draw
 *                        as in a geometry shader chain
 *
 *    The geometry shader is the one of the application, or the one that
 *    captures the transform feedback of the evaluation shader when it is the
 *    last stage (panvk_per_arch(jm_xfb_bind_passthrough_gs)()).
 *
 * Each job waits for the one before it through slot 2.
 *
 * The draws the rasterizer gets are always indirect ones: even when the
 * application draws directly, the number of indices depends on the
 * tessellation levels the control shader computes.
 *
 * Instancing is unrolled: the patches of all the instances are tessellated
 * as one list, and the generated draws have a single instance.
 *
 * How many draws are generated: the index of a vertex is 32 bits wide, which
 * is enough to name the vertices of POLY_TES_MAX_PATCHES_PER_DRAW patches.
 * The tessellator lets the indices of the patches behind those wrap, and the
 * prefix sum kernel cuts the patches in as many draws as it takes, each with
 * its own copy of the tessellation parameters that says which patch it
 * starts from (poly_tess_params::first_patch). The CPU knows how many that
 * is for a direct draw. For an indirect draw it is as many as the patches
 * that fit in the heap can need, and the draws that end up without patches
 * are Null jobs.
 *
 * Memory: the tessellation parameters are uploaded for each draw and reach
 * the shaders through the poly.tess_params sysval. A direct draw takes the
 * outputs of the vertex and control shaders and the per-patch arrays of the
 * tessellator from the varying pool of the command buffer; an indirect draw
 * takes them from the poly heap, in the setup kernel. Domain points and
 * indices always come from the heap, and so does everything the geometry
 * shader stages write: every tessellated draw uses it.
 *
 * The heap doesn't grow, and what a patch takes from it depends on its
 * tessellation levels, which only the GPU knows: counting draws doesn't
 * bound what tessellated draws take in a batch. So each tessellated draw
 * starts from an empty heap. Its chain begins with a job that resets the
 * heap and waits for the draws queued before it in the batch: this assumes
 * that once a MALLOC_VERTEX job has completed, nothing reads the indices and
 * the vertex data it was given anymore. The draw that uses the heap next
 * resets it the same way. A draw that doesn't fit in the heap all by itself
 * is dropped by the kernels (libpan/tessellation.cl).
 *
 * With a geometry shader, the vertex stages on the two sides of the
 * tessellator each have their vertex parameters (struct poly_vertex_params):
 * the vertex shader writes what the control shader reads, the evaluation
 * shader what the geometry shader reads. The poly.vertex_params sysval is
 * switched from the first to the second once the tessellator is queued.
 */

struct panvk_jm_poly_chain;

/* Jobs the geometry shader stages of one generated draw queue at most: the
 * setup kernel, the evaluation shader, the jobs of the pre-GS stage, the
 * main and the transform feedback variants of the geometry shader, and two
 * for the query counters of each vertex stream.
 *
 * The pre-GS stage queues the count variant and the pre-GS kernel, and
 * WRITE_VALUE jobs that zero 64 bits each, in front of the counters they
 * start from zero: one for every two words of the count buffer, which has a
 * word per vertex stream at most, and one for every two of the scratch
 * counters, of which there is one per stream. A geometry shader that wants a
 * count per input primitive has the prefix sum kernel instead of the jobs
 * that zero the count buffer, which is no more jobs. */
#define PANVK_JM_TESS_GS_JOBS_PER_DRAW                                         \
   (2 /* setup kernel, evaluation shader */ +                                 \
    2 /* count variant, pre-GS kernel */ +                                    \
    DIV_ROUND_UP(POLY_MAX_VERTEX_STREAMS, 2) /* count buffer */ +             \
    DIV_ROUND_UP(POLY_MAX_VERTEX_STREAMS, 2) /* scratch counters */ +         \
    2 /* main and transform feedback variants */ +                            \
    (2 * POLY_MAX_VERTEX_STREAMS) /* query counters */)

/* Tessellation state of a poly chain. */
struct panvk_jm_tess_chain {
   /* The tessellation control shader, NULL when the draw is not
    * tessellated. */
   const struct panvk_shader *tcs;

   /* Tessellator modes of the control and evaluation shaders, merged. */
   struct panvk_tess_info info;

   /* Vertices of an input patch. */
   uint32_t patch_size;

   /* How many draws the tessellator generates, and their parameters:
    * arrays of that many struct poly_tess_params and
    * VkDrawIndexedIndirectCommand, and with a geometry shader, of struct
    * poly_vertex_params and struct poly_geometry_params for its stages. */
   uint32_t draw_count;
   uint64_t tess_params;
   uint64_t out_draws;
   uint64_t gs_vertex_params;
   uint64_t gs_geometry_params;

   /* The compute jobs of the control shader and of the tessellator, in the
    * order they are queued. */
   struct pan_ptr tcs_job;
   struct pan_ptr count_job;
   struct pan_ptr prefix_sum_job;
   struct pan_ptr tess_job;
};

/* Whether the triangles the tessellator generates have their winding
 * reversed with respect to what the rasterizer state says, with the shaders
 * and the tessellation domain origin that are set now. The tessellator
 * always emits the same winding: counter-clockwise ordering and a lower-left
 * domain origin each flip which face is the front one. In front of a
 * geometry shader the evaluation shader swaps the vertices instead
 * (poly_tess_params::ccw), and nothing is flipped. */
bool panvk_per_arch(jm_tess_flips_front_face)(
   const struct panvk_cmd_buffer *cmdbuf);

/* The parts of the poly chain that differ for a tessellated draw
 * (chain->tess.tcs is set), see panvk_per_arch(jm_poly_draw)(). */

/* Fill chain->tess from the bound shaders and the dynamic state. Returns
 * false if the draw has nothing to tessellate. */
bool panvk_per_arch(jm_tess_chain_init)(struct panvk_cmd_buffer *cmdbuf,
                                        struct panvk_jm_poly_chain *chain);

/* Upload the vertex, tessellation and geometry parameters of the draw, with
 * the buffers a direct draw can size on the CPU, and tell chain->draw how
 * many jobs and draws to expect. */
VkResult panvk_per_arch(jm_tess_prepare_params)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

/* The first of the draws the rasterizer gets, for jm_draw_prepare(): an
 * indexed indirect draw whose command is the first element of
 * poly_tess_params::out_draws and whose indices are in the poly heap, or
 * with a geometry shader, the draw of its rasterization variant. */
void panvk_per_arch(jm_tess_init_raster_draw)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

/* Queue the job that empties the poly heap for the chain, see the memory
 * notes above. Also used by the first chain behind a tessellated draw. */
VkResult panvk_per_arch(jm_tess_reset_heap)(struct panvk_cmd_buffer *cmdbuf,
                                            struct panvk_jm_poly_chain *chain);

/* Stages, in the order of the list above. */
VkResult panvk_per_arch(jm_tess_stage_setup_indirect)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);
VkResult panvk_per_arch(jm_tess_stage_tcs)(struct panvk_cmd_buffer *cmdbuf,
                                           struct panvk_jm_poly_chain *chain);
VkResult panvk_per_arch(jm_tess_stage_tessellate)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);
VkResult panvk_per_arch(jm_tess_stage_count_prims)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

/* Last stage: the generated draws, each behind the geometry shader stages if
 * there is a geometry shader. Replaces the draw stage of the chain. */
VkResult panvk_per_arch(jm_tess_stage_draws)(
   struct panvk_cmd_buffer *cmdbuf, struct panvk_jm_poly_chain *chain);

#endif
