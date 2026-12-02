/*
 * Copyright 2024 Collabora Ltd.
 * Copyright 2025 Arm Ltd.
 * SPDX-License-Identifier: MIT
 */
#include "compiler/libcl/libcl.h"
#include "compiler/libcl/libcl_vk.h"
#include "genxml/gen_macros.h"

#include "vulkan/panvk_cmd_ts.h"

#if (PAN_ARCH >= 10)
static inline uint64_t
compute_timestamp_query_result(global uint64_t *report_addr,
                               uint32_t report_count, uint32_t op,
                               uint32_t sq_mask, bool *available)
{
   uint64_t result = 0;

   /* Compute min/max and keep track of which streams had non-zero results. */
   switch (op) {
   case PANVK_QUERY_TS_OP_MIN: {
      result = ULONG_MAX;
      for (uint32_t i = 0; i < report_count - 1; ++i) {
         uint64_t r = report_addr[i];
         if (r != 0 && (sq_mask & (1 << i))) {
            result = min(result, report_addr[i]);
            sq_mask &= ~(1 << i);
         }
      }
      if (result == ULONG_MAX)
         result = 0;
      break;
   }
   case PANVK_QUERY_TS_OP_MAX: {
      for (uint32_t i = 0; i < report_count - 1; ++i) {
         uint64_t r = report_addr[i];
         if (r != 0 && (sq_mask & (1 << i))) {
            result = max(result, report_addr[i]);
            sq_mask &= ~(1 << i);
         }
      }
      break;
   }
   default:
      UNREACHABLE("Invalid timestamp op");
      break;
   }

   /* The result is available if all subqueues have written their value. */
   *available = sq_mask == 0;

   return result;
}

KERNEL(1)
panlib_copy_ts_query_result(uint64_t pool_addr, global uint32_t *available_addr,
                            uint32_t query_stride, uint32_t first_query,
                            uint32_t query_count, uint64_t dst_addr,
                            uint64_t dst_stride, uint32_t query_type,
                            uint32_t flags, uint32_t report_count)
{
   uint32_t i = cl_global_id.x;

   if (i >= query_count)
      return;

   uintptr_t dst = dst_addr + ((uint64_t)i * dst_stride);

   uint32_t query = first_query + i;
   global uint64_t *report_addr =
      (global uint64_t *)(pool_addr + ((uint64_t)query * query_stride));

   uint64_t result = 0;

   /* The last report is always metadata. */
   uint64_t info = report_addr[report_count - 1];
   uint32_t op = panvk_timestamp_info_get_op(info);
   uint32_t sq_mask = panvk_timestamp_info_get_sq_mask(info);

   bool available = false;
   /* If no subqueue should write a result, the query is uninitialized. */
   if (sq_mask != 0)
      result = compute_timestamp_query_result(report_addr, report_count, op,
                                              sq_mask, &available);

   if ((flags & VK_QUERY_RESULT_PARTIAL_BIT) || available)
      vk_write_query(dst, 0, flags, result);

   if (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT)
      vk_write_query(dst, 1, flags, available);
}

#else

/* The query memory of the Job Manager architectures is described in
 * vulkan/panvk_query_pool.h: a query returns result_count values, each of
 * them the sum of reports_per_result consecutive 64-bit reports, and has a
 * 32-bit availability word. The kernels below don't need to know more about
 * the type of the queries. */

static inline void
write_summed_query_result(uintptr_t dst_addr, int32_t idx, uint32_t flags,
                          global uint64_t *report_addr, uint32_t report_count)
{
   uint64_t value = 0;

   for (uint32_t i = 0; i < report_count; i++)
      value += report_addr[i];

   vk_write_query(dst_addr, idx, flags, value);
}

KERNEL(1)
panlib_copy_query_result(uint64_t pool_addr, global uint32_t *available_addr,
                         uint32_t query_stride, uint32_t first_query,
                         uint32_t query_count, uint64_t dst_addr,
                         uint64_t dst_stride, uint32_t flags,
                         uint32_t result_count, uint32_t reports_per_result)
{
   uint32_t i = cl_global_id.x;

   if (i >= query_count)
      return;

   uint32_t query = first_query + i;
   uintptr_t dst = dst_addr + ((uint64_t)i * dst_stride);
   global uint64_t *report_addr =
      (global uint64_t *)(pool_addr + ((uint64_t)query * query_stride));

   bool available = available_addr[query];

   if ((flags & VK_QUERY_RESULT_PARTIAL_BIT) || available) {
      for (uint32_t r = 0; r < result_count; r++) {
         write_summed_query_result(dst, r, flags,
                                   &report_addr[r * reports_per_result],
                                   reports_per_result);
      }
   }

   /* The availability comes after the values. */
   if (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) {
      vk_write_query(dst, result_count, flags, available);
   }
}

KERNEL(1)
panlib_clear_query_result(uint64_t pool_addr, global uint32_t *available_addr,
                          uint32_t query_stride, uint32_t first_query,
                          uint32_t query_count, uint32_t report_count,
                          uint32_t availaible_value)
{
   uint32_t i = cl_global_id.x;

   if (i >= query_count)
      return;

   uint32_t query = first_query + i;
   global uint64_t *report_addr =
      (global uint64_t *)(pool_addr + ((uint64_t)query * query_stride));

   available_addr[query] = availaible_value;

   for (uint32_t i = 0; i < report_count; i++)
      report_addr[i] = 0;
}

#if PAN_ARCH == 9
/* Add to a report the sum of value_count 32-bit values that are in memory,
 * value_stride bytes apart, times multiplier. For the counters of queries
 * (vulkan/panvk_cmd_query.h) when what to add is only known on the GPU.
 *
 * Dispatched with a single invocation. The report is read, added to and
 * written back without any protection: the job that runs this and the other
 * jobs that add to the same report are kept apart by job order. */
KERNEL(1)
panlib_query_add(global uint64_t *report, uint64_t values_addr,
                 uint32_t value_stride, uint32_t value_count,
                 uint32_t multiplier)
{
   uint64_t sum = 0;

   for (uint32_t i = 0; i < value_count; i++) {
      global uint32_t *value =
         (global uint32_t *)(values_addr + ((uint64_t)i * value_stride));

      sum += *value;
   }

   *report += sum * multiplier;
}
#endif

#endif
