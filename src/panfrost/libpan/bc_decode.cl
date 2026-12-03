/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */
#include "compiler/libcl/libcl.h"
#include "bc_decode.h"

#if PAN_ARCH == 9
/*
 * Decodes a region of a mip level of an emulated BC image into its decoded
 * plane(s). One invocation per 4x4 block: x and y index the block in the
 * region, z the array layer or 3D slice.
 *
 * src points at the first block of the region in the raw plane, dst at the
 * corresponding texel of the decoded plane; the layer strides step to the
 * next layer or slice. width and height are the size of the region in texels,
 * cut at the edges of the mip level, so the decoded plane is not written past
 * them. dst_alt, when not 0, gets the same blocks decoded with the other
 * signedness (fmt ^ PAN_BC_SIGNED); it has the layout of dst.
 */
KERNEL2D(4, 4)
panlib_bc_decode(global const uchar *src, uint64_t src_layer_stride,
                 uint32_t src_row_stride, global uchar *dst,
                 global uchar *dst_alt, uint64_t dst_layer_stride,
                 uint32_t dst_row_stride, uint32_t width, uint32_t height,
                 uint32_t fmt, global const struct pan_bc_tables *tables)
{
   uint32_t x = cl_global_id.x * 4, y = cl_global_id.y * 4;

   if (x >= width || y >= height)
      return;

   uint32_t block_size = pan_bc_block_size_B(fmt);
   global const uint32_t *words =
      (global const uint32_t *)(src + cl_global_id.z * src_layer_stride +
                                (uint64_t)cl_global_id.y * src_row_stride +
                                cl_global_id.x * block_size);
   uint32_t blk[4];

   blk[0] = words[0];
   blk[1] = words[1];
   blk[2] = block_size > 8 ? words[2] : 0;
   blk[3] = block_size > 8 ? words[3] : 0;

   uint64_t dst_offset = cl_global_id.z * dst_layer_stride +
                         (uint64_t)y * dst_row_stride +
                         x * pan_bc_texel_size_B(fmt);
   uint32_t w = MIN2(width - x, 4), h = MIN2(height - y, 4);

   pan_bc_decode_block(tables, blk, fmt, dst + dst_offset, dst_row_stride, w,
                       h);

   if (dst_alt) {
      pan_bc_decode_block(tables, blk, fmt ^ PAN_BC_SIGNED,
                          dst_alt + dst_offset, dst_row_stride, w, h);
   }
}
#endif
