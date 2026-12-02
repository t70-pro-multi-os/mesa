/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_QUERY_H
#define PANVK_CMD_QUERY_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "genxml/gen_macros.h"

struct panvk_occlusion_query_state {
#if PAN_ARCH >= 10
   uint64_t syncobj;
#endif
   uint64_t ptr;
   enum mali_occlusion_mode mode;
};

#if PAN_ARCH >= 10
struct panvk_prims_generated_query_state {
   uint64_t syncobj;
   uint64_t ptr;
};
#endif

#if PAN_ARCH == 9
#include "poly/geometry.h"

#include "panvk_query_pool.h"

/*
 * Counters of the active queries (v9)
 * ===================================
 *
 * Primitives generated, transform feedback and pipeline statistics queries
 * are made of counters (panvk_query_pool.h): numbers that draws and
 * dispatches add to while the query is active. This is the command buffer
 * side of a counter. Whoever knows a number adds it in one of two ways:
 *
 *    on the CPU   panvk_query_counter_add(), when the number is known while
 *                 the command is recorded (a direct draw, a dispatch). It
 *                 ends up in the CPU report of the counter when the query
 *                 ends. Costs nothing on the GPU.
 *    on the GPU   a job that adds to the GPU report, whose address is
 *                 gpu_report: a kernel of src/poly that is given the address
 *                 (they add 32-bit numbers to the low word), or
 *                 panvk_per_arch(jm_query_counter_add_gpu)() for numbers
 *                 that are in memory (jm/panvk_cmd_buffer.h).
 *
 * A counter that is not counting has a null gpu_report, and both ways are
 * to do nothing then: check with panvk_query_counter_active() before
 * queueing jobs.
 */
struct panvk_query_counter {
   /* Device address of the GPU report of the counter, zero when nothing is
    * to be counted: no query with this counter is active, or a meta
    * operation is in progress (meta draws and dispatches are not the
    * application's). */
   uint64_t gpu_report;

   /* What was added on the CPU since the query began. */
   uint64_t cpu_value;
};

static inline bool
panvk_query_counter_active(const struct panvk_query_counter *counter)
{
   return counter->gpu_report != 0;
}

static inline void
panvk_query_counter_add(struct panvk_query_counter *counter, uint64_t value)
{
   if (panvk_query_counter_active(counter))
      counter->cpu_value += value;
}

/* The statistics of Vulkan 1.0: VK_QUERY_PIPELINE_STATISTIC_* bits 0 to 10,
 * from input assembly vertices to compute shader invocations. */
#define PANVK_QUERY_STAT_COUNT 11

/* All the counters a command buffer can have active at one time: one query
 * of each type, and for the types that take the index of a vertex stream
 * (CmdBeginQueryIndexedEXT()) one query per stream. */
struct panvk_jm_query_state {
   /* VK_QUERY_TYPE_PRIMITIVES_GENERATED_EXT */
   struct panvk_query_counter prims_generated[POLY_MAX_VERTEX_STREAMS];

   /* VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT:
    * PANVK_QUERY_XFB_COUNTER_WRITTEN and PANVK_QUERY_XFB_COUNTER_NEEDED */
   struct panvk_query_counter xfb[POLY_MAX_VERTEX_STREAMS][PANVK_QUERY_XFB_COUNTERS];

   /* VK_QUERY_TYPE_PIPELINE_STATISTICS, by bit number of the statistic.
    * Only those the pool of the active query was created with count. */
   struct panvk_query_counter stats[PANVK_QUERY_STAT_COUNT];
};

/* The statistics a geometry shader stage adds to, through the pre-GS kernel
 * of src/poly (see jm/panvk_cmd_poly.h). */
#define PANVK_QUERY_GS_STATS                                                   \
   (VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT |             \
    VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT |              \
    VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |                    \
    VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT)

/* The pipeline statistics query being counted, as the kernels of src/poly
 * find it through the poly.pipeline_stats and poly.pipeline_stats_flags
 * sysvals: returns its statistics, zero if no such query is counting, and
 * stores the GPU report of its first counter in first_report.
 *
 * CmdBeginQuery() activates all the counters of a query at once, and they
 * are laid out in the order of the statistic bits, PANVK_QUERY_COUNTER_STRIDE
 * bytes apart (panvk_query_pool.h). So the active counters are the
 * statistics of the query, and the lowest of them is its first counter. */
static inline VkQueryPipelineStatisticFlags
panvk_jm_query_stats_counted(const struct panvk_jm_query_state *state,
                             uint64_t *first_report)
{
   VkQueryPipelineStatisticFlags stats = 0;

   for (unsigned i = 0; i < PANVK_QUERY_STAT_COUNT; i++) {
      if (panvk_query_counter_active(&state->stats[i]))
         stats |= BITFIELD_BIT(i);
   }

   *first_report = stats ? state->stats[ffs(stats) - 1].gpu_report : 0;

#ifndef NDEBUG
   u_foreach_bit(i, stats) {
      assert(state->stats[i].gpu_report ==
             *first_report + (util_bitcount(stats & BITFIELD_MASK(i)) *
                              PANVK_QUERY_COUNTER_STRIDE));
   }
#endif

   return stats;
}

/* For the things that are not the application's (meta operations): stop
 * counting, giving back what to hand to panvk_jm_query_state_resume(). */
static inline struct panvk_jm_query_state
panvk_jm_query_state_suspend(struct panvk_jm_query_state *state)
{
   const struct panvk_jm_query_state saved = *state;

   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; i++) {
      state->prims_generated[i].gpu_report = 0;

      for (unsigned j = 0; j < PANVK_QUERY_XFB_COUNTERS; j++)
         state->xfb[i][j].gpu_report = 0;
   }

   for (unsigned i = 0; i < PANVK_QUERY_STAT_COUNT; i++)
      state->stats[i].gpu_report = 0;

   return saved;
}

static inline void
panvk_jm_query_state_resume(struct panvk_jm_query_state *state,
                            const struct panvk_jm_query_state *saved)
{
   /* Nothing was added in between, and queries can't begin or end inside a
    * meta operation. */
   *state = *saved;
}
#endif

#endif
