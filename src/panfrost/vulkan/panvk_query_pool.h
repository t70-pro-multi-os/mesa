/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_QUERY_POOL_H
#define PANVK_QUERY_POOL_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdint.h>

#include "panvk_mempool.h"
#include "vk_query_pool.h"

#if PAN_ARCH >= 10
#include "panvk_cmd_buffer.h"
#endif

struct panvk_query_report {
   uint64_t value;
};

struct panvk_query_available_obj {
#if PAN_ARCH >= 10
   struct panvk_cs_sync32 sync_obj;
#else
   uint32_t value;
#endif
};

static_assert(sizeof(struct panvk_query_report) == 8,
              "panvk_query_report size is expected to be 8");

#if PAN_ARCH < 10
/*
 * Query memory on the Job Manager architectures (v6, v7, v9)
 * ===========================================================
 *
 * mem            reports_per_query 64-bit reports for each query
 * available_mem  one 32-bit word for each query, non-zero once the query is
 *                available. A WRITE_VALUE job sets it, in a job chain that
 *                runs after the one that produced the reports.
 *
 * A query returns result_count values (the availability comes after them
 * when it is asked for). Each value is the sum of reports_per_result
 * consecutive reports, so that several writers can feed one value without
 * racing with each other:
 *
 *    type                       values                 reports per value
 *    OCCLUSION                  1                      one per shader core
 *                                                      on Bifrost, 1 on
 *                                                      Valhall (written by
 *                                                      the fragment jobs)
 *    TIMESTAMP                  1                      1
 *    PRIMITIVES_GENERATED       1 counter              2
 *    TRANSFORM_FEEDBACK_STREAM  2 counters: primitives 2
 *                               written, then
 *                               primitives needed
 *    PIPELINE_STATISTICS        1 counter for each bit 2
 *                               of pipelineStatistics,
 *                               lowest bit first
 *
 * The last three only exist on v9. A counter is something draws and
 * dispatches add to while the query is active. Its two reports are:
 *
 *    PANVK_QUERY_COUNTER_GPU_REPORT  what jobs add on the GPU, for numbers
 *                                    only the GPU knows (indirect draws,
 *                                    geometry shader output, transform
 *                                    feedback). The kernels of src/poly add
 *                                    32-bit values to its low word and
 *                                    carry nothing into the high word: a
 *                                    counter they add to is exact while its
 *                                    GPU report stays below 2^32 within
 *                                    one query.
 *    PANVK_QUERY_COUNTER_CPU_REPORT  what the command buffer already knew
 *                                    when it was recorded, stored once when
 *                                    the query ends: the job manager has no
 *                                    job that adds an immediate, and a
 *                                    compute job per draw is not something
 *                                    to spend on a direct draw.
 *
 * See struct panvk_query_counter in panvk_cmd_query.h for the command
 * buffer side.
 */
#define PANVK_QUERY_COUNTER_GPU_REPORT 0
#define PANVK_QUERY_COUNTER_CPU_REPORT 1
#define PANVK_QUERY_COUNTER_REPORTS    2

/* Bytes from a counter of a query to the next one. */
#define PANVK_QUERY_COUNTER_STRIDE                                             \
   (PANVK_QUERY_COUNTER_REPORTS * sizeof(struct panvk_query_report))

/* Results of a VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT query, in the
 * order the API returns them. */
#define PANVK_QUERY_XFB_COUNTER_WRITTEN 0
#define PANVK_QUERY_XFB_COUNTER_NEEDED  1
#define PANVK_QUERY_XFB_COUNTERS        2
#endif

struct panvk_query_pool {
   struct vk_query_pool vk;

   uint32_t query_stride;
   uint32_t reports_per_query;

#if PAN_ARCH < 10
   /* What a query returns, see above. */
   uint32_t result_count;
   uint32_t reports_per_result;
#endif

   struct panvk_priv_mem mem;
   struct panvk_priv_mem available_mem;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_query_pool, vk.base, VkQueryPool,
                               VK_OBJECT_TYPE_QUERY_POOL)

static inline uint32_t
panvk_query_available_offset(struct panvk_query_pool *pool, uint32_t query)
{
   assert(query < pool->vk.query_count);
   return query * sizeof(struct panvk_query_available_obj);
}

static inline uint64_t
panvk_query_available_dev_addr(struct panvk_query_pool *pool, uint32_t query)
{
   return panvk_priv_mem_dev_addr(pool->available_mem) +
          panvk_query_available_offset(pool, query);
}

static inline uint64_t
panvk_query_offset(struct panvk_query_pool *pool, uint32_t query)
{
   assert(query < pool->vk.query_count);
   return query * (uint64_t)pool->query_stride;
}

static inline uint64_t
panvk_query_report_dev_addr(struct panvk_query_pool *pool, uint32_t query)
{
   return panvk_priv_mem_dev_addr(pool->mem) + panvk_query_offset(pool, query);
}

#if PAN_ARCH == 9
/* Whether the queries of the pool are made of counters. */
static inline bool
panvk_query_pool_has_counters(const struct panvk_query_pool *pool)
{
   switch (pool->vk.query_type) {
   case VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT:
   case VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
   case VK_QUERY_TYPE_PIPELINE_STATISTICS:
      return true;
   default:
      return false;
   }
}

/* Address of one report of counter number counter of a query. */
static inline uint64_t
panvk_query_counter_report_dev_addr(struct panvk_query_pool *pool,
                                    uint32_t query, uint32_t counter,
                                    uint32_t report)
{
   assert(panvk_query_pool_has_counters(pool));
   assert(counter < pool->result_count);
   assert(report < PANVK_QUERY_COUNTER_REPORTS);

   return panvk_query_report_dev_addr(pool, query) +
          (((counter * PANVK_QUERY_COUNTER_REPORTS) + report) *
           sizeof(struct panvk_query_report));
}
#endif

#endif
