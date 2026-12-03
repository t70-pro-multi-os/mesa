/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"
#include "jm_robust_index.h"

#if PAN_ARCH == 9

/* Copy count indices of a direct draw that goes past the end of its index
 * buffer range, see jm_robust_index.h. The zeros that follow them in dst are
 * written by the CPU. One index per invocation. */
KERNEL(64)
panlib_jm_copy_indices(global uchar *dst, constant uchar *src, uint32_t count,
                       uint32_t index_size_log2__3)
{
   const uint32_t i = cl_global_id.x;

   if (i < count)
      panlib_jm_copy_index(dst, src, i, index_size_log2__3);
}

/* Copy the indices of indirect draws that go past their bound range, from
 * the records written by panlib_draw_indirect_array_helper. One workgroup per
 * draw, strided across its lanes; in-range and disabled draws have count == 0
 * and return right away. */
KERNEL(64)
panlib_jm_copy_indirect_indices(
   constant struct panlib_jm_robust_index_copy *copies,
   uint32_t index_size_log2__3)
{
   const struct panlib_jm_robust_index_copy rec = copies[cl_group_id.x];
   const uint32_t lane = cl_local_id.x;

   if (rec.count == 0)
      return;

   global uchar *dst = (global uchar *)rec.dst;
   constant uchar *src = (constant uchar *)rec.src;

   for (uint32_t i = lane; i < rec.in_range; i += 64)
      panlib_jm_copy_index(dst, src, i, index_size_log2__3);

   for (uint32_t i = rec.in_range + lane; i < rec.count; i += 64)
      panlib_jm_zero_index(dst, i, index_size_log2__3);
}

#endif
