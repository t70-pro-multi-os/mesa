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
#include "panvk_query_pool.h"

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

static void
panvk_emit_write_job(struct panvk_cmd_buffer *cmd, struct panvk_batch *batch,
                     enum mali_write_value_type type, uint64_t addr,
                     uint64_t value)
{
   struct pan_ptr job =
      pan_pool_alloc_desc(&cmd->desc_pool.base, WRITE_VALUE_JOB);

   pan_section_pack(job.cpu, WRITE_VALUE_JOB, PAYLOAD, payload) {
      payload.type = type;
      payload.address = addr;
      payload.immediate_value = value;
   };

   panvk_jm_add_job(batch, MALI_JOB_TYPE_WRITE_VALUE, PANVK_JM_JOB_BARRIER, 0,
                    0, &job);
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
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_clear_query_result_struct(&precomp_ctx, panlib_1d(query_count),
                                    PANLIB_BARRIER_NONE, push);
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

   panvk_emit_clear_queries(cmd, pool, false, firstQuery, queryCount);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdWriteTimestamp2)(VkCommandBuffer commandBuffer,
                                   VkPipelineStageFlags2 stage,
                                   VkQueryPool queryPool, uint32_t query)
{
   UNUSED VK_FROM_HANDLE(panvk_cmd_buffer, cmd, commandBuffer);
   UNUSED VK_FROM_HANDLE(panvk_query_pool, pool, queryPool);

   panvk_stub();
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
 *            job once its reports are final (see results_from)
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

/* Which jobs write the reports of a query, which tells when the query can
 * be made available. */
enum panvk_jm_query_results_from {
   /* The fragment jobs, which only exist once the batch is closed: ending
    * the query closes the batch. Inside a render pass that means the
    * framebuffer is written out and read back for what follows. */
   PANVK_JM_QUERY_RESULTS_FROM_FRAGMENT_JOBS,
};

struct panvk_jm_query_ops {
   /* How many values the index of CmdBegin/EndQueryIndexedEXT() can take:
    * one for the types that have no use for it, the number of vertex
    * streams for the others. */
   uint32_t index_count;

   enum panvk_jm_query_results_from results_from;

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
   .results_from = PANVK_JM_QUERY_RESULTS_FROM_FRAGMENT_JOBS,
   .begin = begin_occlusion_query,
   .end = end_occlusion_query,
};

/* The types that can be begun and ended. A new type adds its ops here, the
 * layout of its queries in CreateQueryPool(), and nothing else in this
 * file. */
static const struct panvk_jm_query_ops *
get_query_ops(const struct panvk_query_pool *pool)
{
   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_OCCLUSION:
      return &occlusion_query_ops;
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

   ops->end(cmd, pool, query, index);

   assert(ops->results_from == PANVK_JM_QUERY_RESULTS_FROM_FRAGMENT_JOBS);

   bool end_sync = cmd->cur_batch != NULL;

   /* Close to ensure we are sync and flush caches */
   if (end_sync)
      panvk_per_arch(cmd_close_batch)(cmd);

   const bool had_batch = cmd->cur_batch != NULL || end_sync;
   struct panvk_batch *batch = panvk_jm_reserve_jobs(cmd, view_count);

   for (uint32_t i = 0; i < view_count; i++) {
      panvk_emit_write_job(cmd, batch, MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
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
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmd);
   panlib_copy_query_result_struct(&precomp_ctx, panlib_1d(query_count),
                                   PANLIB_BARRIER_NONE, push);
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

   /* XXX: Do we really need that barrier when EndQuery already handle it? */
   if ((flags & VK_QUERY_RESULT_WAIT_BIT) && cmd->cur_batch != NULL) {
      close_batch(cmd, true);
   }

   uint64_t dst_addr = panvk_buffer_gpu_ptr(dst_buffer, dstOffset);
   panvk_meta_copy_query_pool_results(cmd, pool, firstQuery, queryCount,
                                      dst_addr, stride, flags);
}
