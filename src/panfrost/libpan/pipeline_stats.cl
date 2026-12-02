/*
 * Copyright 2023 Alyssa Rosenzweig
 * Copyright 2023 Valve Corporation
 * Copyright © 2026 lexia lim
 *
 * The counting of draws follows libagx_increment_ia() and
 * libagx_increment_ia_restart() of src/asahi/libagx/geometry.cl.
 *
 * SPDX-License-Identifier: MIT
 */

#include "poly/geometry.h"
#include "jm_patch.h"

#if PAN_ARCH == 9
/*
 * Pipeline statistics on the Job Manager (v9)
 * ===========================================
 *
 * The counters of a pipeline statistics query are described in
 * vulkan/panvk_cmd_query.h. What the CPU knows when a command is recorded it
 * counts itself; the kernels below count what only the GPU knows: the
 * parameters of indirect commands, the indices of draws with primitive
 * restart, and anything that is subject to a predicate.
 *
 * Each report argument is the GPU report of a counter, or null if that
 * statistic is not being counted. The workgroups of a job add to the
 * reports with atomics. Other jobs read, add to and write back the same
 * reports without atomics (panlib_query_add, the pre-GS kernel of
 * src/poly): every job that adds to a report is queued with a job barrier,
 * which keeps them apart. Nothing else is written, so a batch that is
 * submitted again counts again, as it should.
 */

/* Add value to a 64-bit report that other workgroups of the job add to at
 * the same time. mesa_clc gives the kernels 32-bit atomics only: the low
 * word takes the low half of value, the high word the high half and the
 * carry out of the low word. Whatever order the atomics of the workgroups
 * land in, the report holds the whole sum once they are done. Reports are
 * little-endian, like everything the GPU reads and writes. */
static inline void
add_to_report(global uint64_t *report, uint64_t value)
{
   if (!report || !value)
      return;

   volatile global atomic_uint *lo = (volatile global atomic_uint *)report;
   volatile global atomic_uint *hi = lo + 1;
   const uint32_t value_lo = (uint32_t)value;
   const uint32_t value_hi = (uint32_t)(value >> 32);
   const uint32_t old_lo = atomic_fetch_add(lo, value_lo);
   const uint32_t carry = (uint32_t)(old_lo + value_lo) < old_lo ? 1 : 0;

   if (value_hi + carry)
      atomic_fetch_add(hi, value_hi + carry);
}

/* Threads in a workgroup of panlib_query_add_draw_stats. */
#define DRAW_STATS_WG_SIZE 128

/* The indices of a draw with primitive restart are cut into one share of
 * consecutive indices per thread. Restart indices are not vertices, and each
 * run of indices between two of them makes primitives of its own: what a
 * thread finds in its share is summed up as follows. */
struct restart_share {
   /* Indices that are not the restart index. */
   uint32_t vertices;

   /* Whether the share holds a restart index. */
   uint32_t restarts;

   /* Indices in front of the first restart index of the share (all of them
    * if it has none), and behind its last one. Those runs go on in the
    * shares on either side. */
   uint32_t head;
   uint32_t tail;

   /* Primitives of the runs that begin and end inside the share. */
   uint32_t prims;
};

static struct restart_share
scan_restart_share(uint64_t index_buffer, uint32_t index_size_B,
                   uint32_t index_buffer_range_el, uint32_t restart_index,
                   uint32_t start, uint32_t end, enum mesa_prim prim)
{
   struct restart_share share = {0};
   uint32_t run = 0;

   for (uint32_t i = start; i < end; i++) {
      const uint32_t index =
         poly_load_index(index_buffer, index_buffer_range_el, i, index_size_B);

      if (index != restart_index) {
         share.vertices++;
         run++;
         continue;
      }

      if (share.restarts)
         share.prims += u_decomposed_prims_for_vertices(prim, run);
      else
         share.head = run;

      share.restarts = 1;
      run = 0;
   }

   if (share.restarts)
      share.tail = run;
   else
      share.head = run;

   return share;
}

/* The vertices and primitives of one instance of an indexed draw with
 * primitive restart: index_count indices from first_index on. Every thread
 * of the workgroup calls this and scans its share; thread 0 then joins the
 * shares, in order, adding the primitives of each run that crosses from one
 * share to the next when the run ends. The results are only valid in thread
 * 0.
 *
 * That is index_count / DRAW_STATS_WG_SIZE index loads per thread and one
 * pass over the shares, for every topology and however many restarts there
 * are. */
static void
count_restarted_draw(local struct restart_share *shares,
                     uint64_t index_buffer, uint32_t index_size_B,
                     uint32_t index_buffer_range_el, uint32_t first_index,
                     uint32_t index_count, enum mesa_prim prim,
                     uint64_t *vertices, uint64_t *prims)
{
   const uint32_t restart_index = 0xffffffffu >> (32 - (index_size_B * 8));
   const uint32_t tid = cl_local_id.x;
   const uint64_t per_thread =
      index_count / DRAW_STATS_WG_SIZE +
      (index_count % DRAW_STATS_WG_SIZE != 0 ? 1 : 0);
   const uint32_t start = min(tid * per_thread, (uint64_t)index_count);
   const uint32_t end = min(start + per_thread, (uint64_t)index_count);

   shares[tid] = scan_restart_share(index_buffer, index_size_B,
                                    index_buffer_range_el, restart_index,
                                    first_index + start, first_index + end,
                                    prim);

   barrier(CLK_LOCAL_MEM_FENCE);

   *vertices = 0;
   *prims = 0;

   if (tid != 0)
      return;

   uint32_t run = 0;

   for (uint32_t t = 0; t < DRAW_STATS_WG_SIZE; t++) {
      const struct restart_share share = shares[t];

      *vertices += share.vertices;

      if (share.restarts) {
         *prims += u_decomposed_prims_for_vertices(prim, run + share.head);
         *prims += share.prims;
         run = share.tail;
      } else {
         run += share.head;
      }
   }

   *prims += u_decomposed_prims_for_vertices(prim, run);
}

/* Count the input assembly and vertex shader statistics of an array of
 * draws, and the clipping statistics when no geometry shader sits in front
 * of the clipper (the pre-GS kernel of src/poly counts those otherwise).
 *
 * The draws are laid out as for panlib_draw_indirect_array_helper: draw i
 * reads its command at cmds + i * cmd_stride (VkDrawIndirectCommand, or
 * VkDrawIndexedIndirectCommand when index_size_B is not zero: both start
 * with the count, the instance count and the first vertex or index), has
 * the draw index first_draw + i, and is drawn if that is below max_draw_count
 * and below the 32-bit count at draw_count_addr if there is one. Index
 * counts are clamped to the bound range the way the draws are.
 *
 * Every vertex is a vertex shader invocation, and every primitive goes
 * through the clipper. Everything is multiplied by multiplier, the number of
 * times each draw is replayed (the views of a multiview render pass).
 *
 * Dispatch one workgroup per draw, panlib_1d(number of draws). The threads
 * of a workgroup share the scan of the indices of a draw with primitive
 * restart; for any other draw thread 0 does all the work. */
KERNEL(DRAW_STATS_WG_SIZE)
panlib_query_add_draw_stats(global uint64_t *ia_vertices,
                            global uint64_t *ia_primitives,
                            global uint64_t *vs_invocations,
                            global uint64_t *clipping_invocations,
                            global uint64_t *clipping_primitives,
                            uint64_t cmds, uint32_t cmd_stride,
                            uint64_t draw_count_addr, uint32_t first_draw,
                            uint32_t max_draw_count, uint64_t index_buffer,
                            uint32_t index_size_B,
                            uint32_t index_buffer_range_el,
                            uint32_t restart_enable, uint32_t prim,
                            uint32_t multiplier, uint64_t pred_addr,
                            uint32_t pred_inverted)
{
   local struct restart_share shares[DRAW_STATS_WG_SIZE];
   const uint32_t draw = cl_group_id.x;

   /* Every thread of the workgroup takes the same way out of here, and to
    * the barrier of count_restarted_draw(). */
   if (!panlib_jm_predicate_pass(pred_addr, pred_inverted))
      return;

   if (first_draw + draw >=
       panlib_jm_draw_count(draw_count_addr, max_draw_count))
      return;

   constant uint32_t *cmd =
      (constant uint32_t *)(cmds + ((uint64_t)draw * cmd_stride));
   uint32_t count = cmd[0];
   const uint32_t instance_count = cmd[1];
   const uint32_t first = cmd[2];

   if (index_size_B) {
      count = first < index_buffer_range_el
                 ? min(count, index_buffer_range_el - first)
                 : 0;
   }

   if (!count || !instance_count)
      return;

   uint64_t vertices, prims;

   /* A null index buffer reads as zeros, which are never the restart
    * index. */
   if (index_size_B && restart_enable && index_buffer) {
      count_restarted_draw(shares, index_buffer, index_size_B,
                           index_buffer_range_el, first, count, prim,
                           &vertices, &prims);
   } else {
      vertices = count;
      prims = u_decomposed_prims_for_vertices(prim, count);
   }

   if (cl_local_id.x != 0)
      return;

   const uint64_t replays = (uint64_t)instance_count * multiplier;

   vertices *= replays;
   prims *= replays;

   add_to_report(ia_vertices, vertices);
   add_to_report(vs_invocations, vertices);
   add_to_report(ia_primitives, prims);
   add_to_report(clipping_invocations, prims);
   add_to_report(clipping_primitives, prims);
}

/* Count the compute shader invocations of an indirect dispatch: cmd is its
 * VkDispatchIndirectCommand, workgroup_size the number of invocations of a
 * workgroup.
 *
 * Dispatch with panlib_1d(1). */
KERNEL(1)
panlib_query_add_dispatch_stats(global uint64_t *cs_invocations,
                                constant uint32_t *cmd,
                                uint32_t workgroup_size, uint64_t pred_addr,
                                uint32_t pred_inverted)
{
   if (!panlib_jm_predicate_pass(pred_addr, pred_inverted))
      return;

   const uint64_t workgroups = (uint64_t)cmd[0] * cmd[1] * cmd[2];

   add_to_report(cs_invocations, workgroups * workgroup_size);
}
#endif
