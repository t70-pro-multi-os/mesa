/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/*
 * CRCs of color attachments on v9 (transaction elimination)
 * =========================================================
 *
 * A fragment job can keep a CRC per tile for one of its color render
 * targets, in a buffer next to the first level of the image, and leave out
 * the tiles whose CRC didn't change when it writes the render target back.
 * That is only right while the stored CRCs match what is in memory. They
 * don't once something else than a fragment job with CRCs on wrote the
 * image, and they don't when the memory gets bound.
 *
 * As on v10, the first word of the header in front of the CRC buffer
 * (panvk_image_plane_crc_header_addr(), PAN_CRC_VALID_OFFSET) says whether
 * the CRCs match: zero when they don't. Binding the image memory zeroes it.
 * On the GPU:
 *
 *  - A render pass with a CRC render target gets two framebuffer descriptors
 *    per batch: one that reads and writes the CRCs, and one for CRCs that
 *    don't match. If the render pass covers the whole image, the second one
 *    only writes the CRCs, and every tile of the render target
 *    (pan_fb_desc_info::crc_write_only). Otherwise the CRCs of the tiles
 *    outside the render area would stay stale, and the second one has no
 *    CRC at all. A kernel at the end of the vertex/tiler/compute chain of
 *    the batch gives the fragment job one of the two depending on the
 *    header, and marks the CRCs valid if the render pass covers the whole
 *    image (panlib_jm_crc_select_fbd()).
 *  - The other render targets of the render pass with a CRC header are
 *    written without CRCs (the hardware keeps them for one render target),
 *    and so are images written by compute copies or that come with content
 *    from outside (acquired from an external queue family, or in the
 *    PREINITIALIZED layout): their header is zeroed.
 *  - The header is zeroed too when an image leaves the UNDEFINED layout: the
 *    memory may have been written through another resource bound to it, CRC
 *    header included. Swapchain images are the exception: what else is bound
 *    to their memory has the same CRCs.
 *
 * The job chains of a device run one after the other, and the kernel waits
 * for the jobs queued before it in its chain: whatever zeroes a header is
 * done when the next kernel reads it, and a kernel is done before the next
 * fragment job that writes the image.
 *
 * An image with CRCs has one layer (panvk_should_checksum()), so a render pass
 * with CRCs has one framebuffer descriptor per batch.
 */

#include "genxml/gen_macros.h"

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_precomp.h"
#include "panvk_image.h"
#include "panvk_image_view.h"

#include "libpan.h"
#include "pan_fb.h"

#include "vk_render_pass.h"

bool
panvk_per_arch(jm_crc_may_be_used)(const struct panvk_cmd_buffer *cmdbuf)
{
   const struct panvk_rendering_state *render = &cmdbuf->state.gfx.render;

   for (unsigned i = 0; i < ARRAY_SIZE(render->fb.store.rts); i++) {
      if (render->fb.store.rts[i].crc_header_addr ||
          render->fb.spill.store.rts[i].crc_header_addr)
         return true;
   }

   return false;
}

void
panvk_per_arch(jm_crc_prepare_fragment)(
   struct panvk_cmd_buffer *cmdbuf, const struct pan_fb_desc_info *fbd_info,
   uint32_t layer_count, struct pan_ptr frag_job,
   struct util_dynarray *deferred_writes)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   struct pan_fb_crc_rt_info crc_info;
   const bool has_crc = GENX(pan_fb_get_crc_rt_info)(fbd_info, &crc_info);

   /* A render pass can't have more layers than its attachments. */
   assert(!has_crc || layer_count == 1);

   /* The stored render targets that don't get CRCs from this batch. */
   for (unsigned i = 0; i < fbd_info->fb->rt_count; i++) {
      const struct pan_fb_store_target *rt = &fbd_info->store->rts[i];

      if (!rt->store || !rt->crc_header_addr ||
          (has_crc && crc_info.rt == (int)i))
         continue;

      const struct panvk_jm_deferred_write write = {
         .phase = PANVK_JM_DEFERRED_WRITE_RESULT,
         .type = MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
         .addr = rt->crc_header_addr + PAN_CRC_VALID_OFFSET,
         .value = 0,
      };

      util_dynarray_append(deferred_writes, write);
   }

   if (!has_crc)
      return;

   assert(frag_job.gpu);

   const bool covers_image = pan_fb_is_fully_covered(fbd_info->fb);

   /* Without room for the kernel in the chain, the fragment job gets the
    * descriptor that only writes CRCs: that one is right whether the CRCs
    * match or not, and leaves them as valid as they were. */
   const bool no_room = batch->vtc_jc.job_index >= PANVK_JM_MAX_JOB_INDEX;

   /* The second descriptor, for CRCs that don't match the image. It only
    * writes CRCs if that makes them all match. Otherwise it has none: the
    * tiles are written as without CRCs, and the CRCs stay invalid. */
   struct pan_ptr invalid_fbd = panvk_cmd_alloc_dev_mem(
      cmdbuf, desc, batch->fb.desc_stride, pan_alignment(FRAMEBUFFER));
   if (!invalid_fbd.gpu)
      return;

   struct pan_fb_desc_info invalid_info = *fbd_info;
   struct pan_fb_store store_without_crc;

   if (covers_image || no_room) {
      invalid_info.crc_write_only = true;
   } else {
      store_without_crc = *fbd_info->store;
      for (unsigned i = 0; i < ARRAY_SIZE(store_without_crc.rts); i++)
         store_without_crc.rts[i].crc_header_addr = 0;
      invalid_info.store = &store_without_crc;
   }

   const bool has_zs_ext = GENX(pan_fb_needs_zs_crc_ext)(&invalid_info);
   const struct pan_fb_descs invalid_descs =
      panvk_jm_fb_descs(invalid_fbd.cpu, has_zs_ext);
   const uint64_t invalid_fbd_ptr =
      invalid_fbd.gpu | GENX(pan_emit_fb_desc)(&invalid_info, &invalid_descs);

   pan_section_unpack(frag_job.cpu, FRAGMENT_JOB, PAYLOAD, payload);
   const uint64_t rw_fbd_ptr = payload.framebuffer;

   if (no_room) {
      pan_section_pack(frag_job.cpu, FRAGMENT_JOB, PAYLOAD, cfg) {
         cfg = payload;
         cfg.framebuffer = invalid_fbd_ptr;
      }
      return;
   }

   ASSERTED const struct pan_tls_info tlsinfo = batch->tlsinfo;
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmdbuf);

   panlib_jm_crc_select_fbd(&precomp_ctx, panlib_1d(1),
                            PANLIB_BARRIER_JM_BARRIER,
                            crc_info.header_addr + PAN_CRC_VALID_OFFSET,
                            frag_job.gpu, rw_fbd_ptr, invalid_fbd_ptr,
                            covers_image);

   /* The thread storage descriptor of the batch is emitted already. */
   assert(batch->tlsinfo.tls.size == tlsinfo.tls.size &&
          batch->tlsinfo.wls.size == tlsinfo.wls.size);
}

/* Zero the CRC header at crc_header_addr from a job of the current batch,
 * opening one if there is none: it runs after everything recorded before,
 * and before the next kernel that reads the header. */
void
panvk_per_arch(jm_crc_invalidate)(struct panvk_cmd_buffer *cmdbuf,
                                  uint64_t crc_header_addr)
{
   if (!crc_header_addr)
      return;

   struct panvk_batch *batch = panvk_jm_reserve_jobs(cmdbuf, 1);

   panvk_jm_add_write_value_job(cmdbuf, batch,
                                MALI_WRITE_VALUE_TYPE_IMMEDIATE_32,
                                crc_header_addr + PAN_CRC_VALID_OFFSET, 0, 0);
}

/* Whether an image that leaves old_layout may hold content the CRCs don't
 * know about: written by the host (PREINITIALIZED), or through another
 * resource bound to the same memory, after which the image must leave
 * UNDEFINED before it is used again. The other resources bound to the
 * memory of a swapchain image are images with the same CRCs. */
static bool
layout_invalidates_crc(VkImageLayout old_layout,
                       const struct panvk_image *image)
{
   return old_layout == VK_IMAGE_LAYOUT_PREINITIALIZED ||
          (old_layout == VK_IMAGE_LAYOUT_UNDEFINED &&
           !image->crc_safe_external);
}

/* The rules of the CSF backend (e279576731a, Jakob Sinclair), and the
 * UNDEFINED layout: an image barrier brings content the CRCs don't know
 * about if it leaves the PREINITIALIZED or UNDEFINED layout (see
 * layout_invalidates_crc()), or if it acquires the image from an external
 * queue family that may have written it. WSI images are only read
 * outside. */
static bool
image_barrier_invalidates_crc(const VkImageMemoryBarrier2 *barrier,
                              const struct panvk_image *image)
{
   if (layout_invalidates_crc(barrier->oldLayout, image))
      return true;

   const bool external_acquire =
      barrier->srcQueueFamilyIndex != barrier->dstQueueFamilyIndex &&
      (barrier->srcQueueFamilyIndex == VK_QUEUE_FAMILY_EXTERNAL ||
       barrier->srcQueueFamilyIndex == VK_QUEUE_FAMILY_FOREIGN_EXT);

   if (!external_acquire || image->crc_safe_external)
      return false;

   const VkExternalMemoryAcquireUnmodifiedEXT *unmodified =
      vk_find_struct_const(barrier->pNext,
                           EXTERNAL_MEMORY_ACQUIRE_UNMODIFIED_EXT);

   return !unmodified || !unmodified->acquireUnmodifiedMemory;
}

void
panvk_per_arch(jm_crc_invalidate_for_barriers)(struct panvk_cmd_buffer *cmdbuf,
                                               const VkDependencyInfo *info)
{
   for (uint32_t i = 0; i < info->imageMemoryBarrierCount; i++) {
      const VkImageMemoryBarrier2 *barrier = &info->pImageMemoryBarriers[i];
      const VkImageSubresourceRange *range = &barrier->subresourceRange;
      VK_FROM_HANDLE(panvk_image, image, barrier->image);

      /* The CRCs are those of the first level of the color plane. */
      if (range->baseMipLevel != 0 ||
          !(range->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT))
         continue;

      if (image_barrier_invalidates_crc(barrier, image))
         panvk_per_arch(jm_crc_invalidate)(
            cmdbuf, panvk_image_plane_crc_header_addr(image));
   }
}

void
panvk_per_arch(jm_crc_invalidate_for_rendering)(
   struct panvk_cmd_buffer *cmdbuf, const VkRenderingInfo *info)
{
   if (info->flags & VK_RENDERING_RESUMING_BIT)
      return;

   for (uint32_t i = 0; i < info->colorAttachmentCount; i++) {
      const VkRenderingAttachmentInfo *att = &info->pColorAttachments[i];
      const VkRenderingAttachmentInitialLayoutInfoMESA *initial =
         vk_find_struct_const(att->pNext,
                              RENDERING_ATTACHMENT_INITIAL_LAYOUT_INFO_MESA);

      if (!initial)
         continue;

      VK_FROM_HANDLE(panvk_image_view, iview, att->imageView);
      if (!iview || iview->pview.first_level != 0)
         continue;

      const struct panvk_image *image =
         container_of(iview->vk.image, struct panvk_image, vk);

      if (!layout_invalidates_crc(initial->initialLayout, image))
         continue;

      panvk_per_arch(jm_crc_invalidate)(
         cmdbuf, panvk_image_plane_crc_header_addr(image));
   }
}
