/*
 * Copyright © 2024 Collabora Ltd. and Red Hat Inc.
 * SPDX-License-Identifier: MIT
 */

#include "util/os_time.h"

#include "libpan_dgc.h"
#include "nir_builder.h"

#include "vk_log.h"
#include "vk_meta.h"
#include "vk_pipeline.h"

#include "genxml/gen_macros.h"

#include "panvk_buffer.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_meta.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_macros.h"
#include "panvk_physical_device.h"
#include "panvk_query_pool.h"

#if PAN_ARCH == 9
#include "panvk_cmd_poly.h"
#endif

#include "libpan.h"

static nir_def *
panvk_nir_query_report_dev_addr(nir_builder *b, nir_def *pool_addr,
                                nir_def *query_stride, nir_def *query)
{
   return nir_iadd(b, pool_addr, nir_umul_2x32_64(b, query, query_stride));
}

static nir_def *
panvk_nir_available_dev_addr(nir_builder *b, nir_def *available_addr,
                             nir_def *query)
{
   nir_def *offset = nir_imul_imm(b, query, sizeof(uint32_t));
   return nir_iadd(b, available_addr, nir_u2u64(b, offset));
}

/* WRITE_VALUE jobs of queries wait for everything that was queued before
 * them: what they write is ordered against the query operations that came
 * earlier. */
static void
panvk_emit_write_job(struct panvk_cmd_buffer *cmd, struct panvk_batch *batch,
                     enum mali_write_value_type type, uint64_t addr,
                     uint64_t value)
{
   panvk_jm_add_write_value_job(cmd, batch, type, addr, value,
                                PANVK_JM_JOB_BARRIER);
}

static struct panvk_batch *
open_batch(struct panvk_cmd_buffer *cmd, bool *had_batch)
{
   bool res = cmd->cur_batch != NULL;

   if (!res)
      panvk_per_arch(cmd_open_batch)(cmd);

   *had_batch = res;

   return cmd->cur_batch;
}

static void
close_batch(struct panvk_cmd_buffer *cmd, bool had_batch)
{
   if (!had_batch)
      panvk_per_arch(cmd_close_batch)(cmd);
}

/* Resetting and copying queries are ordered against the queries that ended
 * before them, whose availability may still be a deferred write of the
 * current batch (panvk_per_arch(cmd_defer_write_value)()): a reset recorded
 * now would be overtaken by it and leave a reset query available. Neither
 * command is allowed inside a render pass, so closing the batch costs a job
 * chain and nothing else. */
static void
flush_deferred_writes(struct panvk_cmd_buffer *cmd)
{
   if (cmd->cur_batch &&
       util_dynarray_num_elements(&cmd->cur_batch->deferred_writes,
                                  struct panvk_jm_deferred_write) > 0)
      panvk_per_arch(cmd_close_batch)(cmd);
}

static void
panvk_emit_clear_queries(struct panvk_cmd_buffer *cmd,
                         struct panvk_query_pool *pool, bool availaible,
                         uint32_t first_query, uint32_t query_count)
{
   const struct panlib_clear_query_result_args push = {
      .pool_addr = panvk_priv_mem_dev_addr(pool->mem),
      .available_addr = panvk_priv_mem_dev_addr(pool->available_mem),
      .query_stride = pool->query_stride,
      .first_query = first_query,
      .query_count = query_count,
      .report_count = pool->reports_per_query,
      .availaible_value = availaible,
   };

   bool had_batch;
   open_batch(cmd, &had_batch);

   /* The kernel goes on the open batch, with whatever was recorded since the
    * last barrier, and waits for all the jobs queued before it: query
    * commands on the same query run in the order they were recorded, and a
    * copy sees the resets recorded before it, without the application asking
    * for it. Earlier job chains are done before the batch starts. The copy
    * kernel does the same. */
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_clear_query_result_struct(&precomp_ctx, panlib_1d(query_count),
                                    PANLIB_BARRIER_JM_BARRIER, push);
   close_batch(cmd, had_batch);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdResetQueryPool)(VkCommandBuffer commandBuffer,
                                  VkQueryPool queryPool, uint32_t firstQuery,
                                  uint32_t queryCount)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   if (queryCount == 0)
      return;

   flush_deferred_writes(cmd);
   panvk_emit_clear_queries(cmd, pool, false, firstQuery, queryCount);
}

/*
 * Beginning and ending queries
 * ============================
 *
 * What CmdBeginQueryIndexedEXT() and CmdEndQueryIndexedEXT() do is the same
 * for every type but for the state the draws look at, which is what a type
 * provides through struct panvk_jm_query_ops:
 *
 *    begin   zero the reports of the query with WRITE_VALUE jobs, then
 *            ops->begin()
 *    end     ops->end(), then make the query available with a WRITE_VALUE
 *            job once its reports are final: when the batch the query ends
 *            in is done
 *
 * The memory behind this is described in panvk_query_pool.h.
 */

/* From the Vulkan spec:
 *
 *   "If queries are used while executing a render pass instance that has
 *    multiview enabled, the query uses N consecutive query indices in the
 *    query pool (starting at query) where N is the number of bits set in
 *    the view mask in the subpass the query is used in. How the numerical
 *    results of the query are distributed among the queries is
 *    implementation-dependent."
 *
 * Draws are replayed for each view inside one batch and everything they
 * count lands in the first query. The other N - 1 queries read as zero, but
 * they have to be zeroed and made available like the first one: an
 * application that waits for all N would wait forever.
 */
static uint32_t
query_view_count(const struct panvk_cmd_buffer *cmd)
{
   const struct panvk_rendering_state *render = &cmd->state.gfx.render;

   return render->active && render->view_mask
             ? util_bitcount(render->view_mask)
             : 1;
}

struct panvk_jm_query_ops {
   /* How many values the index of CmdBegin/EndQueryIndexedEXT() can take:
    * one for the types that have no use for it, the number of vertex
    * streams for the others. */
   uint32_t index_count;

   /* The reports are zeroed already. Set up the state the draws read. */
   void (*begin)(struct panvk_cmd_buffer *cmd, struct panvk_query_pool *pool,
                 uint32_t query, VkQueryControlFlags flags, uint32_t index);

   /* Called before the query is made available. */
   void (*end)(struct panvk_cmd_buffer *cmd, struct panvk_query_pool *pool,
               uint32_t query, uint32_t index);
};

static void
begin_occlusion_query(struct panvk_cmd_buffer *cmd,
                      struct panvk_query_pool *pool, uint32_t query,
                      VkQueryControlFlags flags, UNUSED uint32_t index)
{
   cmd->state.gfx.occlusion_query.ptr = panvk_query_report_dev_addr(pool, query);
   cmd->state.gfx.occlusion_query.mode = flags & VK_QUERY_CONTROL_PRECISE_BIT
                                            ? MALI_OCCLUSION_MODE_COUNTER
                                            : MALI_OCCLUSION_MODE_PREDICATE;
   gfx_state_set_dirty(cmd, OQ);
}

static void
end_occlusion_query(struct panvk_cmd_buffer *cmd,
                    UNUSED struct panvk_query_pool *pool,
                    UNUSED uint32_t query, UNUSED uint32_t index)
{
   cmd->state.gfx.occlusion_query.ptr = 0;
   cmd->state.gfx.occlusion_query.mode = MALI_OCCLUSION_MODE_DISABLED;
   gfx_state_set_dirty(cmd, OQ);
}

static const struct panvk_jm_query_ops occlusion_query_ops = {
   .index_count = 1,
   .begin = begin_occlusion_query,
   .end = end_occlusion_query,
};

#if PAN_ARCH == 9
/*
 * Queries made of counters
 * ========================
 *
 * Primitives generated, transform feedback and pipeline statistics queries.
 * Beginning one points the counters of the command buffer
 * (panvk_cmd_query.h) at the reports of the query, and that is all this file
 * has to do with what gets counted: the draws and dispatches look at
 * cmd->state.queries and add to the counters that are active. Ending it
 * stores what was added on the CPU and stops the counters.
 */

/* The counters of the command buffer a query of this pool drives, in the
 * order of the results of the query. Returns how many there are. */
static uint32_t
get_query_counters(struct panvk_cmd_buffer *cmd,
                   const struct panvk_query_pool *pool, uint32_t index,
                   struct panvk_query_counter *counters[PANVK_QUERY_STAT_COUNT])
{
   struct panvk_jm_query_state *state = &cmd->state.queries;
   uint32_t count = 0;

   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
      counters[count++] = &state->prims_generated[index];
      break;

   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
      for (unsigned i = 0; i < PANVK_QUERY_XFB_COUNTERS; i++)
         counters[count++] = &state->xfb[index][i];
      break;

   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      /* The results are in the order of the bits. */
      u_foreach_bit(stat, pool->vk.pipeline_statistics) {
         assert(stat < PANVK_QUERY_STAT_COUNT);
         counters[count++] = &state->stats[stat];
      }
      break;

   default:
      UNREACHABLE("Not a query made of counters");
   }

   assert(count == pool->result_count);

   return count;
}

static void
begin_counter_query(struct panvk_cmd_buffer *cmd,
                    struct panvk_query_pool *pool, uint32_t query,
                    UNUSED VkQueryControlFlags flags, uint32_t index)
{
   struct panvk_query_counter *counters[PANVK_QUERY_STAT_COUNT];
   const uint32_t count = get_query_counters(cmd, pool, index, counters);

   for (uint32_t i = 0; i < count; i++) {
      /* One query of a type (and stream) at a time. */
      assert(!panvk_query_counter_active(counters[i]));

      *counters[i] = (struct panvk_query_counter){
         .gpu_report = panvk_query_counter_report_dev_addr(
            pool, query, i, PANVK_QUERY_COUNTER_GPU_REPORT),
      };
   }
}

static void
end_counter_query(struct panvk_cmd_buffer *cmd, struct panvk_query_pool *pool,
                  uint32_t query, uint32_t index)
{
   struct panvk_query_counter *counters[PANVK_QUERY_STAT_COUNT];
   const uint32_t count = get_query_counters(cmd, pool, index, counters);
   struct panvk_batch *batch = panvk_jm_reserve_jobs(cmd, count);

   for (uint32_t i = 0; i < count; i++) {
      /* What the command buffer counted itself goes in the CPU report, which
       * holds the zero CmdBeginQueryIndexedEXT() queued for it: the job
       * waits for that one, like it waits for everything else. */
      if (counters[i]->cpu_value) {
         panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_64,
                              panvk_query_counter_report_dev_addr(
                                 pool, query, i,
                                 PANVK_QUERY_COUNTER_CPU_REPORT),
                              counters[i]->cpu_value);
      }

      *counters[i] = (struct panvk_query_counter){0};
   }
}

static const struct panvk_jm_query_ops primitives_generated_query_ops = {
   .index_count = POLY_MAX_VERTEX_STREAMS,
   .begin = begin_counter_query,
   .end = end_counter_query,
};

static const struct panvk_jm_query_ops transform_feedback_query_ops = {
   .index_count = POLY_MAX_VERTEX_STREAMS,
   .begin = begin_counter_query,
   .end = end_counter_query,
};

static const struct panvk_jm_query_ops pipeline_statistics_query_ops = {
   .index_count = 1,
   .begin = begin_counter_query,
   .end = end_counter_query,
};

void
panvk_per_arch(jm_query_counter_add_gpu)(
   struct panvk_cmd_buffer *cmd, const struct panvk_query_counter *counter,
   uint64_t values, uint32_t value_stride, uint32_t value_count,
   uint32_t multiplier)
{
   if (!panvk_query_counter_active(counter) || !value_count || !multiplier)
      return;

   assert(cmd->cur_batch);

   const struct panlib_query_add_args push = {
      .report = counter->gpu_report,
      .values_addr = values,
      .value_stride = value_stride,
      .value_count = value_count,
      .multiplier = multiplier,
   };
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);

   panlib_query_add_struct(&precomp_ctx, panlib_1d(1),
                           PANLIB_BARRIER_JM_BARRIER, push);
}

/*
 * Pipeline statistics
 * ===================
 *
 * A pipeline statistics query has one counter per statistic it was created
 * with (panvk_query_pool.h). The commands the statistics are about add to
 * them through the functions below, which the dispatch and draw paths call,
 * and through the poly chain for what a geometry shader does.
 *
 *    input assembly vertices      jm_query_count_draw(), from the parameters
 *    input assembly primitives    of the draw
 *    vertex shader invocations
 *
 *    clipping invocations         jm_query_count_draw() as well, all the
 *    clipping primitives          primitives of a draw reaching the clipper,
 *                                 unless a geometry shader or tessellation
 *                                 shaders are bound
 *
 *    geometry shader invocations  the pre-GS kernel of the poly chain
 *    geometry shader primitives   (jm/panvk_cmd_poly.h), which also counts
 *                                 the clipping statistics of the draws that
 *                                 have a geometry shader. Those of a
 *                                 tessellated draw without one are counted
 *                                 by a kernel behind the tessellator
 *                                 (jm_tess_stage_count_prims())
 *
 *    compute shader invocations   jm_query_count_dispatch()
 *
 *    tessellation control shader  nothing: the compute jobs of these
 *    patches, tessellation        stages are not counted
 *    evaluation shader
 *    invocations
 *
 *    fragment shader invocations  nothing: no job can read a count of them,
 *                                 which is why pipelineStatisticsQuery is
 *                                 not advertised
 *
 * The CPU counts what it knows when the command is recorded. A command
 * whose parameters are in memory (indirect commands), whose primitives
 * depend on memory (primitive restart), or which may not run at all (a
 * predicate is set) is counted by a job of its batch instead: the
 * libpan/pipeline_stats.cl kernels.
 */

static struct panvk_query_counter *
stat_counter(struct panvk_cmd_buffer *cmd,
             VkQueryPipelineStatisticFlagBits stat)
{
   assert(util_is_power_of_two_nonzero(stat));
   return &cmd->state.queries.stats[util_logbase2(stat)];
}

/* Add the vertices of a draw to ia_vertices and vs_invocations, and its
 * primitives to ia_prims, clip_invocations and clip_prims, for those that
 * are counting. */
static void
count_draw(struct panvk_cmd_buffer *cmd, const struct panvk_draw_info *info,
           uint32_t first_draw, struct panvk_query_counter *ia_vertices,
           struct panvk_query_counter *ia_prims,
           struct panvk_query_counter *vs_invocations,
           struct panvk_query_counter *clip_invocations,
           struct panvk_query_counter *clip_prims)
{
   const uint32_t view_mask = cmd->state.gfx.render.view_mask;

   if (!panvk_query_counter_active(ia_vertices) &&
       !panvk_query_counter_active(ia_prims) &&
       !panvk_query_counter_active(vs_invocations) &&
       !panvk_query_counter_active(clip_invocations) &&
       !panvk_query_counter_active(clip_prims))
      return;

   /* A multiview draw is replayed for each view, and so is everything it
    * counts. */
   const uint32_t multiplier = view_mask ? util_bitcount(view_mask) : 1;
   const bool indirect = info->indirect.buffer_dev_addr != 0;
   const bool indexed = info->index.index_size != 0;

   /* A null index buffer reads as zeros, which are never the restart
    * index. */
   const bool restart =
      indexed && info->index.restart_enable && info->index.buffer_dev_addr;
   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmd);

   if (!indirect && !restart && !pred.addr) {
      const uint64_t vertices =
         (uint64_t)info->vertex.count * info->instance.count * multiplier;
      const uint64_t prims =
         (uint64_t)u_decomposed_prims_for_vertices(info->prim,
                                                   info->vertex.count) *
         info->instance.count * multiplier;

      panvk_query_counter_add(ia_vertices, vertices);
      panvk_query_counter_add(vs_invocations, vertices);
      panvk_query_counter_add(ia_prims, prims);
      panvk_query_counter_add(clip_invocations, prims);
      panvk_query_counter_add(clip_prims, prims);
      return;
   }

   struct panlib_query_add_draw_stats_args args = {
      .ia_vertices = ia_vertices->gpu_report,
      .ia_primitives = ia_prims->gpu_report,
      .vs_invocations = vs_invocations->gpu_report,
      .clipping_invocations = clip_invocations->gpu_report,
      .clipping_primitives = clip_prims->gpu_report,
      .cmds = info->indirect.buffer_dev_addr,
      .cmd_stride = info->indirect.stride,
      .draw_count_addr = info->indirect.count_buffer_dev_addr,

      /* The draws [first_draw, first_draw + draw_count) of the draw call, as
       * given to the indirect draw helper. */
      .first_draw = first_draw,
      .max_draw_count = first_draw + info->indirect.draw_count,

      .index_buffer = info->index.buffer_dev_addr,
      .index_size_B = info->index.index_size,
      .restart_enable = restart,
      .prim = info->prim,
      .multiplier = multiplier,
      .pred_addr = pred.addr,
      .pred_inverted = pred.inverted,
   };

   /* The kernel clamps index counts to the bound range, as the draws do. A
    * null index buffer has no range. */
   if (indexed) {
      args.index_buffer_range_el =
         info->index.buffer_dev_addr
            ? info->index.buffer_size / info->index.index_size
            : UINT32_MAX;
   }

   if (!indirect) {
      /* The first words of VkDrawIndexedIndirectCommand: what the kernel
       * reads of a draw. The count of a direct draw is clamped already. */
      const uint32_t direct[3] = {
         info->vertex.count,
         info->instance.count,
         indexed ? info->index.offset : 0,
      };

      args.cmds =
         panvk_cmd_upload_dev_mem(cmd, desc, direct, sizeof(direct), 4).gpu;
      if (!args.cmds)
         return;

      args.cmd_stride = 0;
      args.first_draw = 0;
      args.draw_count_addr = 0;
      args.max_draw_count = 1;
   }

   panvk_jm_reserve_jobs(cmd, 1);

   /* One workgroup per draw. */
   const uint32_t draw_count = indirect ? info->indirect.draw_count : 1;
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_query_add_draw_stats_struct(&precomp_ctx, panlib_1d(draw_count),
                                      PANLIB_BARRIER_JM_BARRIER, args);
}

void
panvk_per_arch(jm_query_count_draw)(struct panvk_cmd_buffer *cmd,
                                    const struct panvk_draw_info *info,
                                    uint32_t first_draw)
{
   struct panvk_query_counter inactive = {0};

   /* Behind a geometry shader or the tessellator, the clipper sees what
    * that stage outputs, and the poly chain counts that. */
   const bool gs = panvk_jm_poly_needed(cmd);

   count_draw(
      cmd, info, first_draw,
      stat_counter(cmd,
                   VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT),
      stat_counter(cmd,
                   VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT),
      stat_counter(cmd,
                   VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT),
      gs ? &inactive
         : stat_counter(cmd,
                        VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT),
      gs ? &inactive
         : stat_counter(cmd,
                        VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT));

   /* Primitives generated (VK_EXT_primitives_generated_query): without a
    * geometry shader or tessellation, the primitives of vertex stream 0 are
    * those input assembly makes, and the other streams get none. The poly
    * chain counts what a geometry shader emits or the tessellator
    * generates. */
   if (!gs) {
      count_draw(cmd, info, first_draw, &inactive,
                 &cmd->state.queries.prims_generated[0], &inactive, &inactive,
                 &inactive);
   }
}

void
panvk_per_arch(jm_query_count_dispatch)(struct panvk_cmd_buffer *cmd,
                                        const struct panvk_shader_variant *cs,
                                        const struct panvk_dispatch_info *info)
{
   struct panvk_query_counter *counter = stat_counter(
      cmd, VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT);

   if (!panvk_query_counter_active(counter))
      return;

   const uint32_t workgroup_size =
      cs->cs.local_size.x * cs->cs.local_size.y * cs->cs.local_size.z;
   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmd);
   uint64_t cmd_addr = info->indirect.buffer_dev_addr;

   if (!cmd_addr && !pred.addr) {
      panvk_query_counter_add(counter, (uint64_t)info->direct.wg_count.x *
                                          info->direct.wg_count.y *
                                          info->direct.wg_count.z *
                                          workgroup_size);
      return;
   }

   if (!cmd_addr) {
      const VkDispatchIndirectCommand direct = {
         .x = info->direct.wg_count.x,
         .y = info->direct.wg_count.y,
         .z = info->direct.wg_count.z,
      };

      cmd_addr =
         panvk_cmd_upload_dev_mem(cmd, desc, &direct, sizeof(direct), 4).gpu;
      if (!cmd_addr)
         return;
   }

   const struct panlib_query_add_dispatch_stats_args args = {
      .cs_invocations = counter->gpu_report,
      .cmd = cmd_addr,
      .workgroup_size = workgroup_size,
      .pred_addr = pred.addr,
      .pred_inverted = pred.inverted,
   };

   panvk_jm_reserve_jobs(cmd, 1);

   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_query_add_dispatch_stats_struct(&precomp_ctx, panlib_1d(1),
                                          PANLIB_BARRIER_JM_BARRIER, args);
}
#endif

/* The types that can be begun and ended. A new type adds its ops here, the
 * layout of its queries in CreateQueryPool(), and nothing else in this
 * file. */
static const struct panvk_jm_query_ops *
get_query_ops(const struct panvk_query_pool *pool)
{
   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
      return &occlusion_query_ops;
#if PAN_ARCH == 9
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
      return &primitives_generated_query_ops;
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
      return &transform_feedback_query_ops;
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      return &pipeline_statistics_query_ops;
#endif
   default:
      UNREACHABLE("Unsupported query type");
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginQueryIndexedEXT)(VkCommandBuffer commandBuffer,
                                        VkQueryPool queryPool, uint32_t query,
                                        VkQueryControlFlags flags,
                                        uint32_t index)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);
   const struct panvk_jm_query_ops *ops = get_query_ops(pool);

   assert(index < ops->index_count);

   /* The queries of all the views are next to each other. */
   const uint32_t report_count =
      query_view_count(cmd) * pool->reports_per_query;
   const bool had_batch = cmd->cur_batch != NULL;
   struct panvk_batch *batch = panvk_jm_reserve_jobs(cmd, report_count);
   uint64_t report_addr = panvk_query_report_dev_addr(pool, query);

   /* From the Vulkan spec:
    *
    *   "When an occlusion query begins, the count of passing samples
    *    always starts at zero."
    *
    * and the same goes for the other types. Resetting the pool is not
    * enough: ResetQueryPool() leaves the reports alone.
    */
   for (unsigned i = 0; i < report_count; i++) {
      panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_64,
                           report_addr + i * sizeof(struct panvk_query_report),
                           0);
   }

   ops->begin(cmd, pool, query, flags, index);

   close_batch(cmd, had_batch);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndQueryIndexedEXT)(VkCommandBuffer commandBuffer,
                                      VkQueryPool queryPool, uint32_t query,
                                      uint32_t index)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);
   const struct panvk_jm_query_ops *ops = get_query_ops(pool);

   assert(index < ops->index_count);

   /* Read before the batch is closed, which doesn't change it, but let's
    * not depend on that. */
   const uint32_t view_count = query_view_count(cmd);
   const bool had_batch = cmd->cur_batch != NULL;

   ops->end(cmd, pool, query, index);

   /* The reports are final when the batch the query ends in is done: its
    * fragment jobs write those of an occlusion query, jobs of its
    * vertex/tiler/compute chain those of counters. The availability is
    * written behind the batch (panvk_per_arch(cmd_defer_write_value)())
    * instead of closing the batch here, which inside a render pass would
    * write the framebuffer out and read it back for the draws that follow.
    *
    * The deferred write needs a batch, like what ops->end() queued. If the
    * batch was only opened for this, closing it is what makes the query
    * available. */
   if (!cmd->cur_batch)
      panvk_per_arch(cmd_open_batch)(cmd);

   for (uint32_t i = 0; i < view_count; i++) {
      panvk_per_arch(cmd_defer_write_value)(
         cmd, PANVK_JM_DEFERRED_WRITE_AVAILABILITY,
         MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
         panvk_query_available_dev_addr(pool, query + i), 1);
   }

   close_batch(cmd, had_batch);
}

/*
 * Timestamps
 * ==========
 *
 * A timestamp query is one report, written by the job manager itself: a
 * WRITE_VALUE job of type System Timestamp stores the GPU's timestamp
 * counter, in the unit timestampPeriod is derived from
 * (pan_kmod_dev_props::timestamp_frequency), and the same counter
 * VK_KHR_calibrated_timestamps reads through the kernel.
 *
 * From the Vulkan spec:
 *
 *   "vkCmdWriteTimestamp2 latches the value of the timer when all previous
 *    commands have completed executing as far as the specified pipeline
 *    stage, and writes the timestamp value to memory."
 *
 * Stages are not tracked here. The job is queued behind the current batch
 * (panvk_per_arch(cmd_defer_write_value)()), so it runs when everything
 * recorded before it is done, fragment jobs included: exact for the last
 * stage, and later than required, which is allowed, for the others. Inside
 * a render pass this does not split the batch.
 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWriteTimestamp2)(VkCommandBuffer commandBuffer,
                                   UNUSED VkPipelineStageFlags2 stage,
                                   VkQueryPool queryPool, uint32_t query)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(cmd->vk.base.device->physical);
   const uint32_t view_count = query_view_count(cmd);
   const bool had_batch = cmd->cur_batch != NULL;

   /* The counter only runs for a job chain when the kernel is asked to keep
    * it running, which takes a kernel that knows how. The feature is not
    * exposed without one; an application that writes timestamps anyway gets
    * zeros rather than a submission the kernel refuses. */
   const enum mali_write_value_type type =
      phys_dev->kmod.dev->props.gpu_can_query_timestamp
         ? MALI_WRITE_VALUE_TYPE_SYSTEM_TIMESTAMP
         : MALI_WRITE_VALUE_TYPE_IMMEDIATE_64;

   if (!cmd->cur_batch)
      panvk_per_arch(cmd_open_batch)(cmd);

   /* From the Vulkan spec:
    *
    *   "If vkCmdWriteTimestamp2 is called while executing a render pass
    *    instance that has multiview enabled, the timestamp uses N
    *    consecutive query indices in the query pool (starting at query)
    *    where N is the number of bits set in the view mask of the subpass
    *    the command is executed in. The resulting query values are
    *    determined by an implementation-dependent choice of one of the
    *    following behaviors:
    *    - The first query is a timestamp value and (if more than one bit is
    *      set in the view mask) zero is written to the remaining queries.
    *    [...]"
    */
   for (uint32_t i = 0; i < view_count; i++) {
      panvk_per_arch(cmd_defer_write_value)(
         cmd, PANVK_JM_DEFERRED_WRITE_RESULT,
         i == 0 ? type : MALI_WRITE_VALUE_TYPE_IMMEDIATE_64,
         panvk_query_report_dev_addr(pool, query + i), 0);
      panvk_per_arch(cmd_defer_write_value)(
         cmd, PANVK_JM_DEFERRED_WRITE_AVAILABILITY,
         MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
         panvk_query_available_dev_addr(pool, query + i), 1);
   }

   close_batch(cmd, had_batch);
}

static void
panvk_meta_copy_query_pool_results(struct panvk_cmd_buffer *cmd,
                                   struct panvk_query_pool *pool,
                                   uint32_t first_query, uint32_t query_count,
                                   uint64_t dst_addr, uint64_t dst_stride,
                                   VkQueryResultFlags flags)
{
   const struct panlib_copy_query_result_args push = {
      .pool_addr = panvk_priv_mem_dev_addr(pool->mem),
      .available_addr = panvk_priv_mem_dev_addr(pool->available_mem),
      .query_stride = pool->query_stride,
      .first_query = first_query,
      .query_count = query_count,
      .dst_addr = dst_addr,
      .dst_stride = dst_stride,
      .flags = flags,
      .result_count = pool->result_count,
      .reports_per_result = pool->reports_per_result,
   };

   bool had_batch;
   open_batch(cmd, &had_batch);

   /* Waits for the jobs queued before it, see panvk_emit_clear_queries(). */
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_copy_query_result_struct(&precomp_ctx, panlib_1d(query_count),
                                   PANLIB_BARRIER_JM_BARRIER, push);
   close_batch(cmd, had_batch);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyQueryPoolResults)(
   VkCommandBuffer commandBuffer, VkQueryPool queryPool, uint32_t firstQuery,
   uint32_t queryCount, VkBuffer dstBuffer, VkDeviceSize dstOffset,
   VkDeviceSize stride, VkQueryResultFlags flags)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);
   VK_FROM_HANDLE(panvk_buffer, dst_buffer, dstBuffer);

   /* VK_QUERY_RESULT_WAIT_BIT needs nothing more: every query that ended
    * before this command is made available by a job chain that runs before
    * the copy, once the deferred writes are flushed. */
   flush_deferred_writes(cmd);

   uint64_t dst_addr = panvk_buffer_gpu_ptr(dst_buffer, dstOffset);
   panvk_meta_copy_query_pool_results(cmd, pool, firstQuery, queryCount,
                                      dst_addr, stride, flags);
}
