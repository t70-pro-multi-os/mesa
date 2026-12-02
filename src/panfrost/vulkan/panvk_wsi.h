/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_WSI_H
#define PANVK_WSI_H

#include <stdint.h>

#include <vulkan/vulkan_core.h>

struct pan_kmod_bo;
struct panvk_device;
struct panvk_physical_device;

VkResult panvk_wsi_init(struct panvk_physical_device *physical_device);
void panvk_wsi_finish(struct panvk_physical_device *physical_device);

struct pan_kmod_bo *panvk_wsi_alloc_display_bo(struct panvk_device *device,
                                               uint64_t size);

#endif
