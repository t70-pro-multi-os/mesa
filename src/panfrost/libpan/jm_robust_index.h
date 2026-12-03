/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/*
 * Index buffers with robustBufferAccess2 on v9.
 *
 * Indices read past the end of the bound index buffer range are zeros. A v9
 * job has no index buffer size the hardware could check, so a draw that goes
 * past the range gets a copy of its indices, followed by zeros.
 *
 * Once the primitives that straddle the end of the range are complete, more
 * zeros only add primitives with two or more identical vertices, which
 * rasterize to nothing, so the copy, and the draw, end after
 * PANLIB_JM_ROBUST_ZERO_INDICES zeros (more than any primitive has
 * vertices). For a point list those primitives are the same point, drawn
 * PANLIB_JM_ROBUST_ZERO_INDICES times instead of once per index; blending,
 * occlusion queries and fragment shader side effects can tell the difference.
 */

#pragma once

#include <stdint.h>
#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"

#define PANLIB_JM_ROBUST_ZERO_INDICES 32

#if PAN_ARCH == 9
/* Copy request written by panlib_draw_indirect_array_helper for an indirect
 * draw that goes past its bound index buffer range, and executed by
 * panlib_jm_copy_indirect_indices. count == 0 means nothing to copy. */
struct panlib_jm_robust_index_copy {
   uint64_t dst;
   uint64_t src;
   uint32_t in_range;
   uint32_t count;
};
#endif

#if PAN_ARCH == 9 && defined(__OPENCL_VERSION__)

#include "poly/geometry.h"

static inline void
panlib_jm_copy_index(global uchar *dst, constant uchar *src, uint32_t i,
                     uint32_t index_size_log2)
{
   if (index_size_log2 == 0)
      dst[i] = src[i];
   else if (index_size_log2 == 1)
      ((global ushort *)dst)[i] = ((constant ushort *)src)[i];
   else
      ((global uint *)dst)[i] = ((constant uint *)src)[i];
}

static inline void
panlib_jm_zero_index(global uchar *dst, uint32_t i, uint32_t index_size_log2)
{
   if (index_size_log2 == 0)
      dst[i] = 0;
   else if (index_size_log2 == 1)
      ((global ushort *)dst)[i] = 0;
   else
      ((global uint *)dst)[i] = 0;
}

/* size_B bytes from the poly heap, or NULL if they don't fit, in which case
 * the heap is left as it was. Capped at half the heap so that geometry chains
 * in the same batch keep a reserved share. */
static inline global uchar *
panlib_jm_heap_try_alloc(global struct poly_heap *heap, uint64_t size_B)
{
   const uint32_t limit = heap->size / 2;

   if (size_B > limit)
      return NULL;

   const uint32_t alloc_B = (uint32_t)size_B;
   volatile atomic_uint *bottom = (volatile atomic_uint *)&heap->bottom;
   uint32_t old = atomic_load(bottom), offset;

   do {
      offset = align(old, 16);
      if (offset < old || offset > limit - alloc_B)
         return NULL;
   } while (!atomic_compare_exchange_weak(bottom, &old, offset + alloc_B));

   return heap->base + offset;
}

#endif
