/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_BC_DECODE_H
#define PANVK_CMD_BC_DECODE_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "vulkan/vulkan_core.h"

#include "panvk_macros.h"

struct panvk_cmd_buffer;
struct panvk_image;

/*
 * Copies into an emulated BC image (struct panvk_image::bc_decoded_planes)
 * write the blocks of plane 0, and transitions out of
 * VK_IMAGE_LAYOUT_ZERO_INITIALIZED_EXT expose all-zero blocks whose decoded
 * texels are not all-zero bytes (e.g. BC1_RGBA and BC6H alpha). These queue
 * the jobs that decode the affected regions into the decoded planes. They do
 * nothing when the image has no decoded planes.
 */
void panvk_per_arch(cmd_bc_decode_memory_to_image)(
   struct panvk_cmd_buffer *cmdbuf, const VkCopyDeviceMemoryImageInfoKHR *info);

void panvk_per_arch(cmd_bc_decode_image_copy)(struct panvk_cmd_buffer *cmdbuf,
                                              const VkCopyImageInfo2 *info);

void panvk_per_arch(cmd_bc_decode_subresource_range)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_image *img,
   const VkImageSubresourceRange *range);

#endif
