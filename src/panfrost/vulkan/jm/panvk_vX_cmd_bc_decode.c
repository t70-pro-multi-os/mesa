/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "vk_format.h"
#include "vk_image.h"

#include "bc_decode.h"
#include "libpan.h"
#include "panvk_cmd_bc_decode.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_precomp.h"
#include "panvk_device.h"
#include "panvk_image.h"
#include "panvk_priv_bo.h"

#include "drm-uapi/drm_fourcc.h"

/* A box of a mip level, in texels of the image. z is the first array layer,
 * or the first slice of a 3D image, depth the number of them. */
struct bc_decode_region {
   uint32_t level;
   VkOffset3D offset;
   VkExtent3D extent;
};

static void
decode_region(struct panvk_cmd_buffer *cmdbuf, const struct panvk_image *img,
              const struct bc_decode_region *r, uint64_t tables)
{
   const VkExtent3D level_extent = vk_image_mip_level_extent(&img->vk, r->level);

   /* The extent of a copy to a compressed image may go past the level
    * extent up to the next block boundary: the decoded plane stops at the
    * level extent. */
   if ((uint32_t)r->offset.x >= level_extent.width ||
       (uint32_t)r->offset.y >= level_extent.height || !r->extent.depth)
      return;

   const uint32_t width =
      MIN2(r->extent.width, level_extent.width - r->offset.x);
   const uint32_t height =
      MIN2(r->extent.height, level_extent.height - r->offset.y);
   if (!width || !height)
      return;

   const bool is_3d = img->vk.image_type == VK_IMAGE_TYPE_3D;
   const struct panvk_image_plane *raw = &img->planes[0];
   const struct panvk_image_plane *dec = &img->planes[1];
   const struct pan_image_slice_layout *raw_slice =
      &raw->plane.layout.slices[r->level];
   const struct pan_image_slice_layout *dec_slice =
      &dec->plane.layout.slices[r->level];
   const uint64_t raw_layer_stride =
      is_3d ? raw_slice->tiled_or_linear.surface_stride_B
            : raw->plane.layout.array_stride_B;
   const uint64_t dec_layer_stride =
      is_3d ? dec_slice->tiled_or_linear.surface_stride_B
            : dec->plane.layout.array_stride_B;
   const uint32_t fmt = panvk_bc_decode_fmt(img->vk.format);

   /* Offsets are multiples of the block size in copies to compressed
    * images. */
   assert(r->offset.x % 4 == 0 && r->offset.y % 4 == 0);

   const uint64_t raw_offset =
      raw_slice->offset_B + r->offset.z * raw_layer_stride +
      (uint64_t)(r->offset.y / 4) * raw_slice->tiled_or_linear.row_stride_B +
      (r->offset.x / 4) * pan_bc_block_size_B(fmt);
   /* Relative to the level, so it also applies to the alternate plane, which
    * has the same format size and the same layout. */
   const uint64_t dec_level_offset =
      r->offset.z * dec_layer_stride +
      (uint64_t)r->offset.y * dec_slice->tiled_or_linear.row_stride_B +
      r->offset.x * pan_bc_texel_size_B(fmt);

   uint64_t dst_alt = 0;
   if (img->bc_decoded_planes > 1) {
      const struct panvk_image_plane *alt = &img->planes[2];
      const struct pan_image_slice_layout *alt_slice =
         &alt->plane.layout.slices[r->level];

      assert(alt_slice->tiled_or_linear.row_stride_B ==
             dec_slice->tiled_or_linear.row_stride_B);
      assert(alt->plane.layout.array_stride_B ==
             dec->plane.layout.array_stride_B);
      dst_alt = alt->plane.base + alt_slice->offset_B + dec_level_offset;
   }

   struct panlib_bc_decode_args args = {
      .src = raw->plane.base + raw_offset,
      .src_layer_stride = raw_layer_stride,
      .src_row_stride = raw_slice->tiled_or_linear.row_stride_B,
      .dst = dec->plane.base + dec_slice->offset_B + dec_level_offset,
      .dst_alt = dst_alt,
      .dst_layer_stride = dec_layer_stride,
      .dst_row_stride = dec_slice->tiled_or_linear.row_stride_B,
      .width = width,
      .height = height,
      .fmt = fmt,
      .tables = tables,
   };

   /* Decode jobs write disjoint parts of the decoded planes (copy regions do
    * not overlap) and depend on nothing in their batch. */
   panvk_jm_reserve_jobs(cmdbuf, 1);

   /* A 4x4 workgroup decodes 4x4 blocks. */
   struct panvk_precomp_ctx ctx = panvk_per_arch(precomp_cs)(cmdbuf);
   panlib_bc_decode_struct(&ctx,
                           panlib_3d(DIV_ROUND_UP(width, 16),
                                     DIV_ROUND_UP(height, 16), r->extent.depth),
                           PANLIB_BARRIER_NONE, args);
}

/* The decode jobs get a batch of their own: batches run one after the other,
 * so they see everything the copy wrote, and what comes next sees the decoded
 * planes the way it would see the result of the copy. */
static void
decode_regions(struct panvk_cmd_buffer *cmdbuf, const struct panvk_image *img,
               uint32_t region_count, const struct bc_decode_region *regions)
{
   struct panvk_device *dev = to_panvk_device(cmdbuf->vk.base.device);

   assert(img->vk.drm_format_mod == DRM_FORMAT_MOD_LINEAR);
   assert(dev->bc_decode_tables);

   if (cmdbuf->cur_batch)
      panvk_per_arch(cmd_close_batch)(cmdbuf);

   panvk_per_arch(cmd_open_batch)(cmdbuf);

   for (uint32_t i = 0; i < region_count; i++)
      decode_region(cmdbuf, img, &regions[i], dev->bc_decode_tables->addr.dev);

   panvk_per_arch(cmd_close_batch)(cmdbuf);
}

/* First array layer (or 3D slice) of a subresource and how many. */
static void
get_layers(const struct panvk_image *img, const VkImageSubresourceLayers *subres,
           int32_t offset_z, uint32_t depth, int32_t *first, uint32_t *count)
{
   if (img->vk.image_type == VK_IMAGE_TYPE_3D) {
      *first = offset_z;
      *count = depth;
   } else {
      *first = subres->baseArrayLayer;
      *count = vk_image_subresource_layer_count(&img->vk, subres);
   }
}

void
panvk_per_arch(cmd_bc_decode_memory_to_image)(
   struct panvk_cmd_buffer *cmdbuf, const VkCopyDeviceMemoryImageInfoKHR *info)
{
   VK_FROM_HANDLE(panvk_image, img, info->image);

   if (!img->bc_decoded_planes || !info->regionCount)
      return;

   STACK_ARRAY(struct bc_decode_region, regions, info->regionCount);

   for (uint32_t i = 0; i < info->regionCount; i++) {
      const VkDeviceMemoryImageCopyKHR *copy = &info->pRegions[i];
      struct bc_decode_region *r = &regions[i];

      r->level = copy->imageSubresource.mipLevel;
      r->offset = copy->imageOffset;
      r->extent = copy->imageExtent;
      get_layers(img, &copy->imageSubresource, copy->imageOffset.z,
                 copy->imageExtent.depth, &r->offset.z, &r->extent.depth);
   }

   decode_regions(cmdbuf, img, info->regionCount, regions);
   STACK_ARRAY_FINISH(regions);
}

void
panvk_per_arch(cmd_bc_decode_image_copy)(struct panvk_cmd_buffer *cmdbuf,
                                         const VkCopyImageInfo2 *info)
{
   VK_FROM_HANDLE(panvk_image, src, info->srcImage);
   VK_FROM_HANDLE(panvk_image, dst, info->dstImage);

   if (!dst->bc_decoded_planes || !info->regionCount)
      return;

   STACK_ARRAY(struct bc_decode_region, regions, info->regionCount);

   for (uint32_t i = 0; i < info->regionCount; i++) {
      const VkImageCopy2 *copy = &info->pRegions[i];
      struct bc_decode_region *r = &regions[i];
      const VkFormat src_fmt = vk_format_get_aspect_format(
         src->vk.format, copy->srcSubresource.aspectMask);
      const VkFormat dst_fmt = vk_format_get_aspect_format(
         dst->vk.format, copy->dstSubresource.aspectMask);

      /* The extent is in texels of the source: one texel of an uncompressed
       * source fills one block of the destination. */
      r->level = copy->dstSubresource.mipLevel;
      r->offset = copy->dstOffset;
      r->extent.width = DIV_ROUND_UP(copy->extent.width,
                                     vk_format_get_blockwidth(src_fmt)) *
                        vk_format_get_blockwidth(dst_fmt);
      r->extent.height = DIV_ROUND_UP(copy->extent.height,
                                      vk_format_get_blockheight(src_fmt)) *
                         vk_format_get_blockheight(dst_fmt);

      /* Copies between 3D and 2D array images map slices to layers. */
      uint32_t depth = src->vk.image_type == VK_IMAGE_TYPE_3D
                          ? copy->extent.depth
                          : vk_image_subresource_layer_count(
                               &src->vk, &copy->srcSubresource);
      get_layers(dst, &copy->dstSubresource, copy->dstOffset.z, depth,
                 &r->offset.z, &r->extent.depth);
   }

   decode_regions(cmdbuf, dst, info->regionCount, regions);
   STACK_ARRAY_FINISH(regions);
}

void
panvk_per_arch(cmd_bc_decode_subresource_range)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_image *img,
   const VkImageSubresourceRange *range)
{
   if (!img->bc_decoded_planes)
      return;

   const uint32_t level_count =
      vk_image_subresource_level_count(&img->vk, range);
   const bool is_3d = img->vk.image_type == VK_IMAGE_TYPE_3D;
   const uint32_t layer_count =
      vk_image_subresource_layer_count(&img->vk, range);
   if (!level_count || (!is_3d && !layer_count))
      return;

   STACK_ARRAY(struct bc_decode_region, regions, level_count);

   for (uint32_t i = 0; i < level_count; i++) {
      const uint32_t level = range->baseMipLevel + i;
      const VkExtent3D extent = vk_image_mip_level_extent(&img->vk, level);

      regions[i] = (struct bc_decode_region){
         .level = level,
         .offset = {0, 0, is_3d ? 0 : (int32_t)range->baseArrayLayer},
         .extent = {extent.width, extent.height,
                    is_3d ? extent.depth : layer_count},
      };
   }

   decode_regions(cmdbuf, img, level_count, regions);
   STACK_ARRAY_FINISH(regions);
}
