/*
 * Copyright © 2024 Collabora Ltd.
 * Copyright © 2026 lexia lim
 *
 * Derived from src/panfrost/vulkan/jm/panvk_vX_cmd_draw_poly.c, which follows
 * csf/panvk_vX_cmd_draw.c (prepare_poly(), launch_gs(), unroll_restart()).
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * Geometry shaders on Valhall GPUs with a Job Manager frontend (v9), see
 * pan_poly.h for the shaders. A draw with a geometry shader becomes a chain
 * of jobs in the vertex/tiler/compute chain of the batch. "SP" is Suppress
 * Prefetch, "barrier" the job barrier, "d1"/"d2" are the dependency slots of
 * the job header:
 *
 *    direct draw (the CPU knows the size of everything):
 *
 *       compute VS     COMPUTE, one workgroup per vertex and instance,
 *                      writes the vertex outputs, d2 = last compute job
 *       [GS count]     COMPUTE, one workgroup per input primitive and
 *                      instance, counts what the geometry shader emits when
 *                      it isn't known at compile time, d2 = previous job
 *       [prefix sum]   COMPUTE panlib_gs_prefix_sum, one workgroup per word
 *                      of a count: turns the counts of each input primitive
 *                      into running totals when transform feedback needs
 *                      them (poly_gs_info::prefix_sum), d2 = previous job
 *       [pre-GS]       COMPUTE, one workgroup, adds the primitives to the
 *                      counters of the queries, clamps what transform
 *                      feedback captures to the room left in the buffers and
 *                      advances their offsets, d2 = previous job
 *       [GS main]      COMPUTE, one workgroup per input primitive and
 *                      instance, writes the index buffer of dynamic
 *                      topologies, d2 = previous job
 *       [XFB]          COMPUTE (barrier), one workgroup per vertex and
 *                      instance of the rasterized draw, stores what
 *                      transform feedback captures, d2 = previous job
 *       draw           MALLOC_VERTEX running the rasterization variant,
 *                      d1 = last compute job (d2 chains the tiler jobs)
 *
 *    The count and pre-GS variants only run while primitives are counted
 *    for a query or captured, the transform feedback variant while they are
 *    captured. The main variant runs for the draw, and for transform
 *    feedback of a dynamic topology, which reads the index buffer it
 *    writes. The draw is left out when rasterization is discarded.
 *
 *    A draw without a geometry shader whose vertex shader captures
 *    transform feedback runs the same chain, without the draw, for the
 *    geometry shader that passes the outputs of the vertex shader through
 *    (pan_poly.h): the compute VS is then the variant that writes what
 *    transform feedback reads. The draw itself is the usual hardware draw
 *    of the vertex shader, queued afterwards.
 *
 *    draw whose size only the GPU knows (primitive restart is unrolled on
 *    the GPU first):
 *
 *       unroll         COMPUTE panlib_unroll_restart, d2 = last compute job
 *       setup          COMPUTE panlib_gs_setup_indirect_jm (SP): fills the
 *                      vertex and geometry parameters from the command
 *                      unroll wrote, and the workgroup counts of the
 *                      compute VS, GS count, GS main and XFB jobs
 *       compute VS     COMPUTE (SP if more follows), d1 = setup
 *       [GS count]     COMPUTE (SP), d1 = setup, d2 = previous job
 *       [prefix sum]   COMPUTE (SP), d2 = previous job
 *       [pre-GS]       COMPUTE (SP), d2 = previous job
 *       [GS main]      COMPUTE (SP if more follows), d1 = setup,
 *                      d2 = previous job
 *       [XFB]          COMPUTE (barrier), d1 = setup, d2 = previous job
 *       helper         COMPUTE panlib_draw_indirect_array_helper (SP),
 *                      d2 = last compute job: completes the draw from
 *                      poly_geometry_params::draw
 *       draw           MALLOC_VERTEX, d1 = helper
 *
 * When the geometry shader writes gl_Layer and the framebuffer is layered,
 * the draw is one MALLOC_VERTEX job per layer, all depending on the job the
 * draw depends on, each going to the tiler context of its layer and keeping
 * the primitives of that layer (panfrost_vs_key::layer_filter). The helper
 * completes all of them, and all but the last have SP.
 *
 * A job patched by an earlier one comes right after its patcher, or after
 * jobs that have Suppress Prefetch set, and depends on the patcher: the job
 * manager must not read a job descriptor before it is patched (the same
 * rules as src/panfrost/vulkan/jm/panvk_cmd_jobs.h).
 *
 * The first job of a chain waits for the last compute job queued before it
 * in the batch (panfrost_jm_batch::last_compute_job): the job manager
 * doesn't promise to run independent jobs in the order they were queued,
 * and the chain may read what a transform feedback or compute job wrote.
 * That orders the chain after the earlier chains and transform feedback jobs
 * of the batch, but not after the hardware draws queued before it, whose
 * vertex and tiler jobs only wait for the previous tiler job. The transform
 * feedback job stores to buffers that such a draw may still be reading, as
 * vertex attributes, indices, uniforms or textures of its vertex stage, so
 * it has the job barrier set: it waits for every job queued before it in the
 * batch, as the transform feedback job of jm_launch_xfb() does. The jobs in
 * front of it write memory of the draw itself, the offsets of the transform
 * feedback buffers and the counters of the queries, which only the pre-GS
 * jobs of the chains touch, and what shaders store to buffers and images,
 * which only a memory barrier orders against other draws
 * (panfrost_memory_barrier() flushes the batch). They don't wait for the
 * earlier draws.
 *
 * Memory: the CPU sizes every buffer of a draw with 64 bits and takes it
 * from the invisible pool of the batch, the parameters from its pool. When
 * the GPU sizes the draw, the CPU sizes it for the worst case, an index
 * buffer without restart index, and gives it a heap of its own (struct
 * poly_heap) that the kernels allocate from. The shaders and kernels of
 * src/poly compute these sizes and offsets with 32 bits, and a draw that
 * doesn't fit in them is left out (poly_size_draw()).
 *
 * Transform feedback: the GPU keeps the offsets in the buffers
 * (panfrost_streamout_target::offset_rsrc). The pre-GS variant reads them,
 * works out how many primitives of the draw fit in what is left of every
 * buffer, and advances them by that. The transform feedback variant stores
 * the vertices of those primitives and nothing past them: a primitive that
 * doesn't fit in one of the buffers of its vertex stream is written to none
 * of them, and is not counted as written.
 */

#include "genxml/gen_macros.h"

#include "pan_bo.h"
#include "pan_cmdstream.h"
#include "pan_context.h"
#include "pan_desc.h"
#include "pan_jm.h"
#include "pan_job.h"
#include "pan_pool.h"
#include "pan_poly.h"
#include "pan_precomp.h"

#include "draw_helper.h"

#include "util/u_math.h"

#if PAN_ARCH != 9
#error "Only Valhall with a Job Manager emulates geometry shaders with job chains"
#endif

/* The shaders of the emulated stages run as 1x1x1 workgroups and rely on
 * workgroup merging, which poly_nir_lower_gs() and the compute variant of the
 * vertex shader allow by construction. */
static const uint32_t poly_wg_size[3] = {1, 1, 1};

/* Whether user indices have the restart index */
static bool
poly_user_indices_restart(const struct pipe_draw_info *info,
                          const struct pipe_draw_start_count_bias *draw)
{
   const void *indices =
      (const uint8_t *)info->index.user + draw->start * info->index_size;

   for (unsigned i = 0; i < draw->count; i++) {
      uint32_t index;

      switch (info->index_size) {
      case 1:
         index = ((const uint8_t *)indices)[i];
         break;
      case 2:
         index = ((const uint16_t *)indices)[i];
         break;
      default:
         index = ((const uint32_t *)indices)[i];
         break;
      }

      if (index == info->restart_index)
         return true;
   }

   return false;
}

/* Whether primitive restart has to be unrolled: the geometry kernels walk
 * the primitives of a list or strip by index and know nothing about restart
 * indices. The CPU sees user indices, and when they don't have the restart
 * index, the draw is drawn without restart. */
static bool
poly_needs_unroll(const struct pipe_draw_info *info,
                  const struct pipe_draw_start_count_bias *draw)
{
   if (!info->index_size || !info->primitive_restart)
      return false;

   return !info->has_user_indices || poly_user_indices_restart(info, draw);
}

/* What the emulation of a draw allocates, in bytes */
struct poly_draw_size {
   uint64_t vertex_outputs;

   /* Index buffer the main variant writes for a dynamic topology */
   uint64_t gs_indices;

   /* The count of each input primitive, which the prefix sum turns into
    * running totals */
   uint64_t counts;

   /* With gpu_params: the index buffer of the unrolled draw, and the heap
    * all of them come from */
   uint64_t unrolled_indices;
   uint64_t heap;
};

/* Size what the emulation of a draw allocates, with 64 bits, from the worst
 * case: a draw that the GPU sizes has no restart index. The shaders and
 * kernels of src/poly compute these sizes and the offsets in the buffers,
 * the number of input primitives and the vertex IDs and instances of the
 * rasterized draw with 32 bits: returns false when one of them doesn't fit.
 */
static bool
poly_size_draw(const struct panfrost_poly_draw *pd, uint64_t vs_outputs,
               struct poly_draw_size *size)
{
   const struct pipe_draw_info *info = pd->info;
   const struct poly_gs_info *gsi = &pd->gs->info;
   const uint64_t limit = UINT32_MAX;
   const uint64_t alloc_limit = INT32_MAX;

   *size = (struct poly_draw_size){0};

   if (pd->draw->count > INT32_MAX)
      return false;

   /* Primitives of an instance, and vertices the vertex shader runs for */
   const uint64_t prims =
      u_decomposed_prims_for_vertices(info->mode, pd->draw->count);
   const uint64_t instances = info->instance_count;
   uint64_t vertices = pd->draw->count;

   if (pd->gpu_params) {
      /* Restart indices only remove primitives from the unrolled list */
      vertices = prims * mesa_vertices_per_prim(info->mode);
      if (vertices > limit)
         return false;

      size->unrolled_indices = vertices * info->index_size;
   }

   if ((prims && instances > limit / prims) ||
       (vertices && instances > limit / vertices))
      return false;

   const uint64_t total_prims = prims * instances;
   const uint64_t total_verts = vertices * instances;

   size->vertex_outputs = total_verts * util_bitcount64(vs_outputs) * 16;

   if (pd->pre_gs && gsi->prefix_sum)
      size->counts = total_prims * gsi->count_words * sizeof(uint32_t);

   uint64_t rast_vertices = 0, rast_instances = 1;

   switch (gsi->shape) {
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      size->gs_indices = total_prims * gsi->max_indices * sizeof(uint32_t);

      /* The largest vertex ID the main variant writes, see
       * calc_unrolled_index_id() in poly_nir_lower_gs.c */
      if (prims && gsi->max_indices) {
         const uint64_t per_instance =
            util_next_power_of_two64(prims) *
            util_next_power_of_two64(gsi->max_indices);

         if (per_instance >= limit || instances > (limit - 1) / per_instance)
            return false;

         rast_vertices = instances * per_instance;
      }
      break;
   case POLY_GS_SHAPE_STATIC_INDEXED:
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      rast_instances = total_prims;
      break;
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      rast_vertices = prims * gsi->max_indices;
      break;
   }

   if (size->unrolled_indices > alloc_limit ||
       size->vertex_outputs > alloc_limit || size->gs_indices > alloc_limit ||
       size->counts > alloc_limit)
      return false;

   if (pd->gpu_params) {
      /* poly_heap_alloc_offs() pads each allocation with its alignment, and
       * fails when the heap is exactly full */
      const unsigned align = 16;

      size->heap = size->unrolled_indices + align + size->counts + align +
                   size->vertex_outputs + align + size->gs_indices + align +
                   align;
   }

   return rast_vertices < limit && rast_instances <= limit &&
          size->heap <= alloc_limit;
}

static bool
poly_prepare_vertex_params(struct panfrost_batch *batch,
                           struct panfrost_poly_draw *pd, uint64_t vs_outputs,
                           const struct poly_draw_size *size)
{
   const struct pipe_draw_info *info = pd->info;
   const struct pipe_draw_start_count_bias *draw = pd->draw;
   struct poly_vertex_params *vp = &pd->vp;

   poly_vertex_params_init(vp, vs_outputs, poly_wg_size);

   /* Unrolling restarts keeps the index size */
   vp->index_size_B = info->index_size;

   /* The setup kernel computes the rest */
   if (pd->gpu_params)
      return true;

   if (info->index_size) {
      /* The address is that of the first index of the draw */
      vp->index_buffer = panfrost_get_index_buffer(batch, info, draw);
      vp->index_buffer_range_el = draw->count;
   }

   poly_vertex_params_set_draw(vp, draw->count, info->instance_count);

   if (size->vertex_outputs) {
      vp->output_buffer =
         pan_pool_alloc_aligned(&batch->invisible_pool.base,
                                size->vertex_outputs, 16)
            .gpu;
      if (!vp->output_buffer)
         return false;
   } else {
      /* Nothing to write, and whatever reads it reads from the sink */
      vp->output_buffer = PAN_SHADER_OOB_ADDRESS;
   }

   return true;
}

/* The address of the 32-bit counter of a query, which the batch writes */
static uint64_t
poly_query_counter(struct panfrost_batch *batch,
                   const struct panfrost_query *query)
{
   struct panfrost_resource *rsrc = pan_resource(query->rsrc);

   panfrost_batch_write_rsrc(batch, rsrc);
   return rsrc->plane.base;
}

/* What the count and pre-GS variants work from:
 *
 *  - The count buffer, where the count variant leaves what the vertex
 *    streams whose count is not static get. Without a prefix sum it adds up
 *    the counts of all the input primitives there, with atomics. With one,
 *    it stores the count of each input primitive, which the prefix sum turns
 *    into running totals for the pre-GS and transform feedback variants:
 *    that buffer is allocated once the number of input primitives is known.
 *  - The counters of the queries, which the pre-GS variant adds to: the
 *    primitives generated in vertex stream 0, and those written to the
 *    transform feedback buffers.
 *  - The transform feedback buffers, their sizes and the offsets the GPU
 *    keeps in them. A buffer the shader captures to and that is not bound
 *    has no room. When nothing is captured, the pre-GS variant still goes
 *    through the buffers of the shader: it is given offsets of its own,
 *    which it advances to no effect.
 *
 * The pre-GS variant adds to 32-bit words. A counter is assumed to stay
 * below 2^32 for the life of its query. */
static bool
poly_prepare_pre_gs(struct panfrost_batch *batch,
                    struct panfrost_poly_draw *pd)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct poly_gs_info *gsi = &pd->gs->info;
   struct poly_geometry_params *gp = &pd->gp;

   if (pd->count_prims) {
      gp->prims_generated_counter[0] =
         poly_query_counter(batch, ctx->prims_generated_query);
   }

   if (gsi->prefix_sum) {
      gp->count_buffer_stride = gsi->count_words * sizeof(uint32_t);
   } else if (gsi->count_words) {
      const unsigned count_size = gsi->count_words * sizeof(uint32_t);
      struct pan_ptr counts =
         pan_pool_alloc_aligned(&batch->pool.base, count_size, 4);
      if (!counts.gpu)
         return false;

      memset(counts.cpu, 0, count_size);
      gp->count_buffer = counts.gpu;
      gp->count_buffer_stride = count_size;
   }

   if (pd->xfb) {
      for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
         struct pipe_stream_output_target *target =
            i < ctx->streamout.num_targets ? ctx->streamout.targets[i] : NULL;
         struct panfrost_resource *offset =
            target ? panfrost_streamout_offset(ctx, target) : NULL;

         if (!offset) {
            gp->xfb_size[i] = 0;
            continue;
         }

         struct panfrost_resource *rsrc = pan_resource(target->buffer);

         util_range_add(&rsrc->base, &rsrc->valid_buffer_range,
                        target->buffer_offset,
                        target->buffer_offset + target->buffer_size);
         panfrost_batch_write_rsrc(batch, rsrc);
         panfrost_batch_write_rsrc(batch, offset);

         gp->xfb_base_original[i] = rsrc->plane.base + target->buffer_offset;
         gp->xfb_size[i] = target->buffer_size;
         gp->xfb_offs_ptrs[i] = offset->plane.base;
      }

      if (pd->count_emitted) {
         gp->xfb_prims_generated_counter[0] =
            poly_query_counter(batch, ctx->prims_emitted_query);
      }
   }

   /* Offsets for the buffers that have none, which stay at zero */
   bool need_zeros = false;
   for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
      if (gsi->xfb && gp->xfb_offs_ptrs[i] == PAN_SHADER_OOB_ADDRESS)
         need_zeros = true;
   }

   if (need_zeros) {
      const unsigned zeros_size = POLY_MAX_SO_BUFFERS * sizeof(uint32_t);
      struct pan_ptr zeros =
         pan_pool_alloc_aligned(&batch->pool.base, zeros_size, 4);
      if (!zeros.gpu)
         return false;

      memset(zeros.cpu, 0, zeros_size);

      for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
         if (gp->xfb_offs_ptrs[i] == PAN_SHADER_OOB_ADDRESS)
            gp->xfb_offs_ptrs[i] = zeros.gpu + (i * sizeof(uint32_t));
      }
   }

   return true;
}

static bool
poly_prepare_geometry_params(struct panfrost_batch *batch,
                             struct panfrost_poly_draw *pd,
                             const struct poly_draw_size *size)
{
   const struct poly_gs_info *gsi = &pd->gs->info;
   const struct pipe_draw_info *info = pd->info;
   const struct pipe_draw_start_count_bias *draw = pd->draw;
   struct poly_geometry_params *gp = &pd->gp;
   const unsigned index_size = poly_gs_index_size(gsi->shape);

   /* The geometry shader sees lists once restarts are unrolled */
   const enum mesa_prim prim =
      pd->gpu_params ? u_decomposed_prim(info->mode) : info->mode;

   poly_geometry_params_init(gp, prim, poly_wg_size);

   /* What nothing provides goes to the sink: the count buffer only exists
    * while primitives are counted or captured, and the counters and
    * transform feedback buffers while they are. */
   gp->count_buffer = PAN_SHADER_OOB_ADDRESS;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      gp->prims_generated_counter[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_prims_generated_counter[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_overflow[i] = PAN_SHADER_OOB_ADDRESS;
   }
   gp->xfb_any_overflow = PAN_SHADER_OOB_ADDRESS;

   for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
      gp->xfb_offs_ptrs[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_base_original[i] = PAN_SHADER_OOB_ADDRESS;
      gp->xfb_base[i] = PAN_SHADER_OOB_ADDRESS;
   }

   if (pd->pre_gs && !poly_prepare_pre_gs(batch, pd))
      return false;

   if (gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
      gp->output_index_buffer =
         pan_pool_upload_aligned(&batch->pool.base, gsi->topology,
                                 gsi->max_indices * index_size, index_size);
      if (!gp->output_index_buffer)
         return false;
   }

   /* The setup kernel computes the rest, and takes the index buffer of
    * dynamic topologies from the heap of the draw. */
   if (pd->gpu_params)
      return true;

   poly_geometry_params_set_draw(gp, prim, gsi->shape, gsi->max_indices,
                                 draw->count, info->instance_count);

   /* Written by the count variant, one count per input primitive */
   if (size->counts) {
      gp->count_buffer =
         pan_pool_alloc_aligned(&batch->invisible_pool.base, size->counts, 16)
            .gpu;
      if (!gp->count_buffer)
         return false;
   }

   /* Written by the main variant, padded with restart indices */
   if (gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED && size->gs_indices) {
      gp->output_index_buffer =
         pan_pool_alloc_aligned(&batch->invisible_pool.base, size->gs_indices,
                                index_size)
            .gpu;
      if (!gp->output_index_buffer)
         return false;
   }

   return true;
}

/* The draw the rasterization variant runs on. It is the draw that
 * launch_gs() makes on CSF, see poly_gs_shape for what the vertex and
 * instance IDs of each shape stand for. When the GPU sizes the draw, the
 * helper completes it from poly_geometry_params::draw. */
static void
poly_prepare_rast_draw(struct panfrost_batch *batch,
                       struct panfrost_poly_draw *pd)
{
   const struct poly_gs_info *gsi = &pd->gs->info;
   const struct poly_geometry_params *gp = &pd->gp;
   const unsigned index_size = poly_gs_index_size(gsi->shape);
   const bool indexed = poly_gs_indexed(gsi->shape);

   pd->rast_info = (struct pipe_draw_info){
      .mode = gsi->mode,
      .index_size = index_size,
      .instance_count = pd->gpu_params ? 1 : gp->draw.instance_count,
   };

   if (indexed) {
      /* Strips are separated by restart indices */
      pd->rast_info.primitive_restart = true;
      pd->rast_info.restart_index = u_uintN_max(index_size * 8);

      if (gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED && pd->gpu_params) {
         /* poly_geometry_params::draw::first_index is an offset in the
          * heap of the draw */
         pd->rast_index_buffer = pd->heap_base;
         pd->rast_index_range_el = pd->heap_size / index_size;
      } else {
         pd->rast_index_buffer = (uint64_t)gp->output_index_buffer;
         pd->rast_index_range_el = gsi->shape == POLY_GS_SHAPE_STATIC_INDEXED
                                      ? gsi->max_indices
                                      : gp->draw.index_count;
      }
   }

   if (pd->gpu_params) {
      /* Placeholders, the helper writes the real ones */
      pd->rast_draw = (struct pipe_draw_start_count_bias){.count = 1};
      pd->rast_indices = pd->rast_index_buffer;
   } else if (indexed) {
      pd->rast_draw = (struct pipe_draw_start_count_bias){
         .count = gp->draw.index_count,
      };
      pd->rast_indices = pd->rast_index_buffer +
                         (uint64_t)gp->draw.first_index * index_size;
   } else {
      pd->rast_draw = (struct pipe_draw_start_count_bias){
         .start = gp->draw.first_vertex,
         .count = gp->draw.vertex_count,
      };
      pd->rast_indices = 0;
   }
}

/* The heap a draw sized by the GPU allocates from: as large as the worst
 * case, and empty. */
static bool
poly_prepare_heap(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
                  const struct poly_draw_size *size)
{
   const struct pan_ptr heap =
      pan_pool_alloc_aligned(&batch->invisible_pool.base, size->heap, 16);
   if (!heap.gpu)
      return false;

   const struct poly_heap state = {
      .base = heap.gpu,
      .size = size->heap,
   };

   pd->heap = pan_pool_upload_aligned(&batch->pool.base, &state,
                                      sizeof(state), 16);
   pd->heap_base = heap.gpu;
   pd->heap_size = size->heap;
   return pd->heap != 0;
}

/* Prepare the parameters and buffers of the draw pd describes. vs_outputs
 * are the outputs the compute variant of the vertex shader writes, packed
 * in location order (poly_vertex_output_address()). */
static bool
poly_prepare(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
             uint64_t vs_outputs)
{
   struct panfrost_context *ctx = batch->ctx;

   struct poly_draw_size size;
   if (!poly_size_draw(pd, vs_outputs, &size)) {
      mesa_loge("jm_poly_prepare: draw too large for the geometry shader "
                "emulation, skipped");
      return false;
   }

   if ((pd->gpu_params && !poly_prepare_heap(batch, pd, &size)) ||
       !poly_prepare_vertex_params(batch, pd, vs_outputs, &size) ||
       !poly_prepare_geometry_params(batch, pd, &size)) {
      mesa_loge("jm_poly_prepare: out of memory for the geometry shader "
                "emulation");
      return false;
   }

   poly_prepare_rast_draw(batch, pd);

   /* Nothing gets rasterized, and nothing gets counted either: the geometry
    * shader has no input primitive. */
   if (!pd->gpu_params &&
       (pd->rast_draw.count == 0 || pd->rast_info.instance_count == 0))
      return false;

   pd->vp_addr = pan_pool_upload_aligned(&batch->pool.base, &pd->vp,
                                         sizeof(pd->vp), 8);
   pd->gp_addr = pan_pool_upload_aligned(&batch->pool.base, &pd->gp,
                                         sizeof(pd->gp), 8);

   ctx->poly.vertex_params = pd->vp_addr;
   ctx->poly.geometry_params = pd->gp_addr;

   return true;
}

bool
GENX(jm_poly_prepare)(struct panfrost_batch *batch,
                      const struct pipe_draw_info *info,
                      const struct pipe_draw_start_count_bias *draw,
                      struct panfrost_poly_draw *pd)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct panfrost_gs_shader *gs =
      ctx->uncompiled[MESA_SHADER_GEOMETRY]->gs;

   *pd = (struct panfrost_poly_draw){
      .info = info,
      .draw = draw,
      .gs = gs,
      .gs_stage = MESA_SHADER_GEOMETRY,
      .gpu_params = poly_needs_unroll(info, draw),
      .count_prims = ctx->active_queries && ctx->prims_generated_query,
      .xfb = gs->info.xfb && ctx->streamout.num_targets > 0,
   };

   pd->count_emitted =
      pd->xfb && ctx->active_queries && ctx->prims_emitted_query;
   pd->pre_gs = pd->count_prims || pd->xfb;

   return poly_prepare(
      batch, pd, ctx->uncompiled[MESA_SHADER_VERTEX]->nir->info.outputs_written);
}

bool
GENX(jm_poly_prepare_xfb)(struct panfrost_batch *batch,
                          const struct pipe_draw_info *info,
                          const struct pipe_draw_start_count_bias *draw,
                          struct panfrost_poly_draw *pd)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_uncompiled_shader *vs = ctx->uncompiled[MESA_SHADER_VERTEX];
   const struct panfrost_gs_shader *gs =
      panfrost_xfb_gs(ctx, vs, u_decomposed_prim(info->mode));
   struct panfrost_compiled_shader *capture_vs = panfrost_xfb_vs_variant(vs);

   if (!gs || !capture_vs)
      return false;

   /* The primitives generated are counted by the CPU, as for any draw
    * without a geometry shader. */
   *pd = (struct panfrost_poly_draw){
      .info = info,
      .draw = draw,
      .gs = gs,
      .gs_stage = MESA_SHADER_VERTEX,
      .capture_vs = capture_vs,
      .gpu_params = poly_needs_unroll(info, draw),
      .xfb = true,
      .count_emitted = ctx->active_queries && ctx->prims_emitted_query,
      .pre_gs = true,
   };

   assert(gs->info.xfb);
   return poly_prepare(batch, pd, vs->xfb_vs->nir->info.outputs_written);
}

/* Fill the COMPUTE job of a compute variant: one 1x1x1 workgroup per item.
 * The resources, FAUs and shader program descriptor are emitted for the
 * variant (see panfrost_emit_variant_env()). A job whose workgroup counts
 * the GPU writes is filled with one workgroup until then. */
static void
poly_fill_compute_job(struct panfrost_batch *batch,
                      const struct panfrost_compiled_shader *cs,
                      const struct panfrost_variant_env *env,
                      struct pan_compute_dim grid, void *job)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   const struct pan_compute_dim local_size = {1, 1, 1};

   pan_section_pack(job, COMPUTE_JOB, PAYLOAD, cfg) {
      cfg.workgroup_size_x = poly_wg_size[0];
      cfg.workgroup_size_y = poly_wg_size[1];
      cfg.workgroup_size_z = poly_wg_size[2];
      cfg.allow_merging_workgroups = cs->info.cs.allow_merging_workgroups;

      /* Split along X, the vertices or primitives of an instance, in tasks
       * of as many workgroups as a task can run threads. The split doesn't
       * depend on the counts, which a patcher may write. */
      cfg.task_axis = MALI_TASK_AXIS_X;
      cfg.task_increment =
         pan_calc_workgroups_per_task(&local_size, &dev->kmod.dev->props);

      cfg.workgroup_count_x = grid.x;
      cfg.workgroup_count_y = grid.y;
      cfg.workgroup_count_z = grid.z;

      cfg.compute.resources = env->resources;
      cfg.compute.shader = env->shader;
      cfg.compute.thread_storage = batch->tls.gpu;
      cfg.compute.fau = env->fau;
      cfg.compute.fau_count = env->fau_count;
   }

   /* The local storage descriptor of the batch serves these jobs too */
   batch->stack_size = MAX2(batch->stack_size, cs->info.tls_size);
   batch->compute_count++;
}

/* Allocate and fill the job of the compute variant of the vertex shader. Its
 * descriptors are those of the vertex stage, attributes included, which the
 * draw prepared. The variant that captures the transform feedback of a
 * vertex shader is not the vertex stage of the draw, and gets descriptors
 * of its own. Returns a null pointer if the variant does nothing. */
static struct pan_ptr
poly_prepare_vs_job(struct panfrost_batch *batch,
                    struct panfrost_poly_draw *pd)
{
   struct panfrost_compiled_shader *vs =
      pd->capture_vs ? pd->capture_vs : batch->ctx->prog[MESA_SHADER_VERTEX];
   assert(vs->key.vs.compute);

   if (!vs->bin.gpu)
      return (struct pan_ptr){0};

   struct panfrost_variant_env env;

   if (pd->capture_vs) {
      GENX(panfrost_emit_variant_env)(batch, MESA_SHADER_VERTEX, vs, &env);
   } else {
      env = (struct panfrost_variant_env){
         .resources = panfrost_emit_resources(batch, MESA_SHADER_VERTEX),
         .shader = batch->rsd[MESA_SHADER_VERTEX],
         .fau = batch->push_uniforms[MESA_SHADER_VERTEX],
         .fau_count =
            DIV_ROUND_UP(batch->nr_push_uniforms[MESA_SHADER_VERTEX], 2),
      };
   }

   const struct pan_compute_dim grid =
      pd->gpu_params ? (struct pan_compute_dim){1, 1, 1}
                     : (struct pan_compute_dim){pd->vp.grid[0],
                                                pd->vp.grid[1],
                                                pd->vp.grid[2]};

   struct pan_ptr job = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);
   poly_fill_compute_job(batch, vs, &env, grid, job.cpu);
   return job;
}

/* Same for a compute variant of the geometry shader, which shares the
 * resources of the geometry stage (panfrost_poly_draw::gs_stage). The main
 * and count variants run once per input primitive and instance, the pre-GS
 * variant once, the transform feedback variant once per vertex (or index) and
 * instance of the rasterized draw. */
static struct pan_ptr
poly_prepare_gs_job(struct panfrost_batch *batch,
                    struct panfrost_poly_draw *pd,
                    enum panfrost_gs_variant variant)
{
   struct panfrost_compiled_shader *cs =
      panfrost_gs_compute_variant(pd->gs, variant);

   if (!cs || !cs->bin.gpu)
      return (struct pan_ptr){0};

   struct panfrost_variant_env env;
   GENX(panfrost_emit_variant_env)(batch, pd->gs_stage, cs, &env);

   struct pan_compute_dim grid = {1, 1, 1};

   if (pd->gpu_params || variant == PANFROST_GS_VARIANT_PRE) {
      /* One workgroup, or what the setup kernel writes */
   } else if (variant == PANFROST_GS_VARIANT_XFB) {
      grid.x = pd->gp.draw.vertex_count;
      grid.y = pd->gp.draw.instance_count;
   } else {
      grid = (struct pan_compute_dim){pd->gp.grid[0], pd->gp.grid[1],
                                      pd->gp.grid[2]};
   }

   struct pan_ptr job = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);
   poly_fill_compute_job(batch, cs, &env, grid, job.cpu);
   return job;
}

static unsigned
poly_last_job(const struct panfrost_batch *batch)
{
   return batch->jm.jobs.vtc_jc.job_index;
}

/* Unroll primitive restart: the input assembly becomes an indexed indirect
 * draw of lists whose indices are in the heap of the draw. Returns the
 * address of the command (VkDrawIndexedIndirectCommand layout). */
static uint64_t
poly_unroll_restart(struct panfrost_batch *batch,
                    struct panfrost_poly_draw *pd, unsigned *dep)
{
   struct panfrost_context *ctx = batch->ctx;
   const struct pipe_draw_info *info = pd->info;
   const struct pipe_draw_start_count_bias *draw = pd->draw;

   const uint32_t in_cmd[5] = {
      draw->count,
      info->instance_count,
      0, /* the index buffer address is that of the first index */
      draw->index_bias,
      0,
   };

   const uint64_t in_draw =
      pan_pool_upload_aligned(&batch->pool.base, in_cmd, sizeof(in_cmd), 4);
   const uint64_t out_draw =
      pan_pool_alloc_aligned(&batch->pool.base, sizeof(in_cmd), 4).gpu;

   const struct panlib_unroll_restart_args args = {
      .out_draw = out_draw,
      .heap = pd->heap,
      .in_draw = in_draw,
      .index_buffer = panfrost_get_index_buffer(batch, info, draw),
      .index_buffer_range_el = draw->count,
      .index_size_log2 = util_logbase2(info->index_size),
      .restart_index = info->restart_index,
      .flatshade_first = ctx->rasterizer->base.flatshade_first,
   };

   panlib_unroll_restart_struct(batch, panlib_1d_with_jm_deps(1, 0, *dep),
                                PANLIB_BARRIER_NONE, args,
                                poly_compact_prim(info->mode));
   *dep = poly_last_job(batch);

   return out_draw;
}

/* Fill the vertex and geometry parameters from the command at draw, and
 * complete the jobs whose size depends on them. Returns the index of the
 * setup job. */
static unsigned
poly_setup(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
           uint64_t draw, uint64_t vs_job, uint64_t count_job, uint64_t gs_job,
           uint64_t xfb_job, unsigned dep)
{
   const struct poly_gs_info *gsi = &pd->gs->info;
   const struct pipe_draw_info *info = pd->info;

   /* Unrolled indices are in the heap, with the index size of the draw */
   const struct panlib_gs_setup_indirect_jm_args args = {
      .vp = pd->vp_addr,
      .gp = pd->gp_addr,
      .heap = pd->heap,
      .index_buffer = pd->heap_base,
      .index_size_B = info->index_size,
      .index_buffer_range_el = pd->heap_size / info->index_size,
      .draw = draw,
      .vs_outputs = pd->vp.outputs,
      .prim = u_decomposed_prim(info->mode),
      /* The count buffer comes from the heap */
      .is_prefix_summing = pd->pre_gs && gsi->prefix_sum,
      .max_indices = gsi->max_indices,
      .shape = gsi->shape,
      .vs_job = vs_job,
      .gs_job = gs_job,
      .count_job = count_job,
      .xfb_job = xfb_job,
   };

   /* The jobs it patches come right after it */
   const enum panlib_barrier barrier =
      (vs_job || count_job || gs_job || xfb_job)
         ? PANLIB_BARRIER_JM_SUPPRESS_PREFETCH
         : PANLIB_BARRIER_NONE;

   panlib_gs_setup_indirect_jm_struct(
      batch, panlib_1d_with_jm_deps(1, 0, dep), barrier, args);
   return poly_last_job(batch);
}

/* Queue the prefix sum of the count buffer, after the job whose index is
 * dep. Returns its index. */
static unsigned
poly_prefix_sum(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
                unsigned dep, bool suppress_prefetch)
{
   const struct panlib_gs_prefix_sum_args args = {
      .gp = pd->gp_addr,
   };

   panlib_gs_prefix_sum_struct(
      batch, panlib_1d_with_jm_deps(pd->gs->info.count_words, 0, dep),
      suppress_prefetch ? PANLIB_BARRIER_JM_SUPPRESS_PREFETCH
                        : PANLIB_BARRIER_NONE,
      args);
   return poly_last_job(batch);
}

/* Complete the MALLOC_VERTEX jobs of the draw, one per layer, from
 * poly_geometry_params::draw */
static unsigned
poly_draw_helper(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
                 uint64_t jobs, unsigned layers, unsigned dep)
{
   const unsigned index_size = pd->rast_info.index_size;

   const struct panlib_draw_indirect_array_helper_args args = {
      .jobs = jobs,
      .job_stride = pan_size(MALLOC_VERTEX_JOB),
      .jobs_per_draw = layers,
      .cmds = pd->gp_addr + offsetof(struct poly_geometry_params, draw),
      .cmd_stride = 0,
      .max_draw_count = 1,
      .index_size_log2 = index_size ? util_logbase2(index_size) : 0,
      .index_buffer = pd->rast_index_buffer,
      .index_range_el = pd->rast_index_range_el,

      /* The rasterization variant reads no draw parameter */
      .first_vertex_offset = PANLIB_JM_NO_SYSVAL,
      .base_instance_offset = PANLIB_JM_NO_SYSVAL,
      .draw_id_offset = PANLIB_JM_NO_SYSVAL,
   };

   panlib_draw_indirect_array_helper_struct(
      batch, panlib_1d_with_jm_deps(1, 0, dep),
      PANLIB_BARRIER_JM_SUPPRESS_PREFETCH, args, index_size != 0);
   return poly_last_job(batch);
}

/* The layers the draw is queued for: all the layers of the framebuffer when
 * the rasterization variant keeps the primitives of one layer, the first one
 * otherwise. */
static unsigned
poly_draw_layers(const struct panfrost_batch *batch)
{
   const struct panfrost_compiled_shader *rast =
      batch->ctx->prog[MESA_SHADER_GEOMETRY];

   return rast->key.vs.layer_filter ? batch->jm.layers.count : 1;
}

/* Queue the MALLOC_VERTEX jobs of the rasterization variant, one per layer,
 * depending on the job whose index is dep. A helper that patches them comes
 * right before them: all of them but the last suppress prefetch. */
static void
poly_queue_draw(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
                const struct pan_ptr *jobs, unsigned layers, unsigned dep,
                bool patched)
{
   const mesa_shader_stage stage = MESA_SHADER_GEOMETRY;
   struct panfrost_compiled_shader *rast = batch->ctx->prog[stage];
   const uint32_t job_stride = pan_size(MALLOC_VERTEX_JOB);

   /* The layer_id sysval changes from one layer to the next. The constants
    * of the stage are put back afterwards. */
   const uint64_t saved_ubos = batch->uniform_buffers[stage];
   const unsigned saved_nr_ubos = batch->nr_uniform_buffers[stage];
   const uint64_t saved_push = batch->push_uniforms[stage];
   const unsigned saved_nr_push = batch->nr_push_uniforms[stage];

   batch->indices = pd->rast_indices;

   for (unsigned l = 0; l < layers; l++) {
      const struct pan_ptr job = {
         .cpu = (uint8_t *)jobs->cpu + ((size_t)l * job_stride),
         .gpu = jobs->gpu + ((uint64_t)l * job_stride),
      };

      batch->jm.layers.current = l;
      if (layers > 1)
         GENX(panfrost_emit_stage_consts)(batch, stage);

      GENX(jm_emit_malloc_vertex_job)(batch, &pd->rast_info, &pd->rast_draw,
                                      rast->info.vs.secondary_enable, job.cpu);

      pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_MALLOC_VERTEX,
                     false, patched && l + 1 < layers, dep, 0, &job, false);
   }

   batch->jm.layers.current = 0;
   batch->uniform_buffers[stage] = saved_ubos;
   batch->nr_uniform_buffers[stage] = saved_nr_ubos;
   batch->push_uniforms[stage] = saved_push;
   batch->nr_push_uniforms[stage] = saved_nr_push;
}

/* The jobs of the chain in front of the draw, in the order they run */
enum poly_job {
   POLY_JOB_VS,
   POLY_JOB_COUNT,
   POLY_JOB_PREFIX_SUM,
   POLY_JOB_PRE,
   POLY_JOB_MAIN,
   POLY_JOB_XFB,
   POLY_NUM_JOBS,
};

/* Prepare the jobs of the compute variants the draw runs. The prefix sum is
 * a kernel, queued when its turn comes: *prefix_sum says whether it runs. */
static void
poly_prepare_jobs(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
                  bool rasterize, struct pan_ptr jobs[POLY_NUM_JOBS],
                  bool *prefix_sum)
{
   const struct poly_gs_info *gsi = &pd->gs->info;

   /* Transform feedback of a dynamic topology reads the index buffer the
    * main variant writes. */
   const bool run_main =
      rasterize || (pd->xfb && gsi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED);

   memset(jobs, 0, POLY_NUM_JOBS * sizeof(*jobs));

   jobs[POLY_JOB_VS] = poly_prepare_vs_job(batch, pd);

   if (pd->pre_gs) {
      jobs[POLY_JOB_COUNT] =
         poly_prepare_gs_job(batch, pd, PANFROST_GS_VARIANT_COUNT);
      jobs[POLY_JOB_PRE] =
         poly_prepare_gs_job(batch, pd, PANFROST_GS_VARIANT_PRE);
   }

   if (run_main) {
      jobs[POLY_JOB_MAIN] =
         poly_prepare_gs_job(batch, pd, PANFROST_GS_VARIANT_MAIN);
   }

   if (pd->xfb) {
      jobs[POLY_JOB_XFB] =
         poly_prepare_gs_job(batch, pd, PANFROST_GS_VARIANT_XFB);
   }

   /* A direct draw without input primitive has no count buffer */
   *prefix_sum = pd->pre_gs && gsi->prefix_sum &&
                 (pd->gpu_params || pd->gp.input_primitives);
}

static void
poly_launch_direct(struct panfrost_batch *batch, struct panfrost_poly_draw *pd,
                   bool rasterize)
{
   struct pan_jc *jc = &batch->jm.jobs.vtc_jc;
   unsigned dep = batch->jm.last_compute_job;

   struct pan_ptr jobs[POLY_NUM_JOBS];
   bool prefix_sum;
   poly_prepare_jobs(batch, pd, rasterize, jobs, &prefix_sum);

   for (unsigned i = 0; i < POLY_NUM_JOBS; i++) {
      if (i == POLY_JOB_PREFIX_SUM) {
         if (prefix_sum)
            dep = poly_prefix_sum(batch, pd, dep, false);
      } else if (jobs[i].gpu) {
         dep = pan_jc_add_job(jc, MALI_JOB_TYPE_COMPUTE, i == POLY_JOB_XFB,
                              false, 0, dep, &jobs[i], false);
      }
   }

   batch->jm.last_compute_job = dep;

   if (rasterize) {
      const unsigned layers = poly_draw_layers(batch);
      struct pan_ptr draw_jobs = pan_pool_alloc_desc_array(
         &batch->pool.base, layers, MALLOC_VERTEX_JOB);
      if (!draw_jobs.cpu) {
         mesa_loge("jm_poly_launch: out of memory for the draw");
         return;
      }

      poly_queue_draw(batch, pd, &draw_jobs, layers, dep, false);
   }
}

static void
poly_launch_gpu_sized(struct panfrost_batch *batch,
                      struct panfrost_poly_draw *pd, bool rasterize)
{
   struct pan_jc *jc = &batch->jm.jobs.vtc_jc;
   unsigned dep = batch->jm.last_compute_job;

   const uint64_t draw = poly_unroll_restart(batch, pd, &dep);

   /* The jobs the setup kernel completes must exist before it is queued,
    * and be queued right after it. The prefix sum and the pre-GS variant,
    * whose sizes are fixed, are not among them but sit between them. */
   struct pan_ptr jobs[POLY_NUM_JOBS];
   bool prefix_sum;
   poly_prepare_jobs(batch, pd, rasterize, jobs, &prefix_sum);

   const bool patched[POLY_NUM_JOBS] = {
      [POLY_JOB_VS] = true,
      [POLY_JOB_COUNT] = true,
      [POLY_JOB_MAIN] = true,
      [POLY_JOB_XFB] = true,
   };

   const unsigned setup =
      poly_setup(batch, pd, draw, jobs[POLY_JOB_VS].gpu,
                 jobs[POLY_JOB_COUNT].gpu, jobs[POLY_JOB_MAIN].gpu,
                 jobs[POLY_JOB_XFB].gpu, dep);
   dep = setup;

   /* The last job the setup kernel completes. Until it is queued, the job
    * manager must not fetch ahead. */
   int last_patched = -1;
   for (unsigned i = 0; i < POLY_NUM_JOBS; i++) {
      if (jobs[i].gpu && patched[i])
         last_patched = i;
   }

   for (int i = 0; i < POLY_NUM_JOBS; i++) {
      if (i == POLY_JOB_PREFIX_SUM) {
         if (prefix_sum)
            dep = poly_prefix_sum(batch, pd, dep, i < last_patched);
         continue;
      }

      if (!jobs[i].gpu)
         continue;

      /* The setup job waited for everything before it */
      const unsigned dep1 = patched[i] ? setup : 0;
      const unsigned dep2 = dep != setup || !patched[i] ? dep : 0;

      dep = pan_jc_add_job(jc, MALI_JOB_TYPE_COMPUTE, i == POLY_JOB_XFB,
                           i < last_patched, dep1, dep2, &jobs[i], false);
   }

   batch->jm.last_compute_job = dep;

   if (rasterize) {
      const unsigned layers = poly_draw_layers(batch);
      struct pan_ptr draw_jobs = pan_pool_alloc_desc_array(
         &batch->pool.base, layers, MALLOC_VERTEX_JOB);
      if (!draw_jobs.cpu) {
         mesa_loge("jm_poly_launch: out of memory for the draw");
         return;
      }

      const unsigned helper =
         poly_draw_helper(batch, pd, draw_jobs.gpu, layers, dep);
      poly_queue_draw(batch, pd, &draw_jobs, layers, helper, true);
   }
}

void
GENX(jm_poly_launch)(struct panfrost_batch *batch,
                     struct panfrost_poly_draw *pd, bool rasterize)
{
   if (pd->gpu_params)
      poly_launch_gpu_sized(batch, pd, rasterize);
   else
      poly_launch_direct(batch, pd, rasterize);
}
