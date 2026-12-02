/*
 * Copyright © 2021 Collabora Ltd.
 * Copyright © 2025 Arm Ltd.
 *
 * Derived from tu_wsi.c:
 * Copyright © 2016 Red Hat
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <xf86drm.h>
#include <xf86drmMode.h>

#include "panvk_wsi.h"
#include "panvk_device.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"

#include "util/macros.h"
#include "vk_util.h"
#include "wsi_common.h"

static VKAPI_PTR PFN_vkVoidFunction
panvk_wsi_proc_addr(VkPhysicalDevice physicalDevice, const char *pName)
{
   VK_FROM_HANDLE(panvk_physical_device, pdevice, physicalDevice);
   struct panvk_instance *instance = to_panvk_instance(pdevice->vk.instance);

   return vk_instance_get_proc_addr_unchecked(&instance->vk, pName);
}

static bool
panvk_can_present_on_device(VkPhysicalDevice pdevice, int fd)
{
   drmDevicePtr device;
   if (drmGetDevice2(fd, 0, &device) != 0)
      return false;
   /* Allow on-device presentation for all devices with bus type PLATFORM.
    * Other device types such as PCI or USB should use the PRIME blit path. */
   bool match = device->bustype == DRM_BUS_PLATFORM;

   drmFreeDevice(&device);

   return match;
}

#ifdef VK_USE_PLATFORM_DISPLAY_KHR
/* drmModeGetConnectorCurrent() returns the state of the last probe and does
 * not probe again: right after the open, this process can be DRM master of
 * an idle device until the display WSI drops master, and a probe (EDID
 * reads, mode lists) would make that longer. A connector that was never
 * probed is in an unknown state and counts as connected.
 */
static bool
panvk_kms_has_connected_output(int fd)
{
   drmModeResPtr res = drmModeGetResources(fd);
   if (!res)
      return false;

   bool connected = false;
   for (int i = 0; i < res->count_connectors && !connected; i++) {
      drmModeConnectorPtr conn =
         drmModeGetConnectorCurrent(fd, res->connectors[i]);
      if (!conn)
         continue;

      connected = conn->connection != DRM_MODE_DISCONNECTED;
      drmModeFreeConnector(conn);
   }

   drmModeFreeResources(res);
   return connected;
}

/* Firmware framebuffer drivers keep the mode that the boot firmware set up.
 * They can stay registered next to the display controller that drives the
 * same screen, and their only output is always connected.
 */
static bool
panvk_kms_is_firmware_framebuffer(int fd)
{
   static const char *const names[] = {
      "simpledrm",
      "ofdrm",
      "efidrm",
      "vesadrm",
   };

   drmVersionPtr version = drmGetVersion(fd);
   if (!version)
      return false;

   bool match = false;
   for (unsigned i = 0; i < ARRAY_SIZE(names) && !match; i++)
      match = version->name && !strcmp(version->name, names[i]);

   drmFreeVersion(version);
   return match;
}

/* Rank of a display device, lower is better, or -1 if it cannot present.
 * Devices with a connected output come before devices without one, and
 * among them a display controller comes before a firmware framebuffer.
 */
static int
panvk_kms_display_rank(int fd, bool need_output)
{
   if (!drmIsKMS(fd))
      return -1;

   /* The display WSI imports the dma-buf of every swapchain image. */
   uint64_t prime = 0;
   if (drmGetCap(fd, DRM_CAP_PRIME, &prime) ||
       !(prime & DRM_PRIME_CAP_IMPORT))
      return -1;

   const bool output = panvk_kms_has_connected_output(fd);
   if (need_output && !output)
      return -1;

   return (output ? 0 : 2) + (panvk_kms_is_firmware_framebuffer(fd) ? 1 : 0);
}

/* Mali GPUs have no display engine: the display controller of the SoC is a
 * separate DRM device on the platform bus, with a KMS-capable primary node
 * and no render node. VK_KHR_display needs an fd of that device.
 *
 * Without VK_EXT_acquire_drm_display, only a device with a connected output
 * is taken, so that a SoC with several display drivers presents on the one
 * that drives a screen. With it, a device without a connected output is
 * taken when there is no other. When the fd opened here is DRM master at
 * init, the display WSI accepts vkAcquireDrmDisplayEXT() only for an fd of
 * the same device, so the device chosen here is then the one that the
 * application must acquire displays on.
 *
 * Among devices of the same rank, the first one in drmGetDevices2() order is
 * taken.
 *
 * The selection follows v3dv's try_display_device() and pvr's
 * pvr_drm_device_is_compatible_display().
 */
static int
panvk_wsi_open_display_device(const struct panvk_physical_device *pdev,
                              bool need_output)
{
   drmDevicePtr devices[64];
   int count = drmGetDevices2(0, devices, ARRAY_SIZE(devices));
   if (count < 1)
      return -1;

   /* drmGetDevices2() returns the number of devices found, which can be more
    * than the array holds.
    */
   count = MIN2(count, (int)ARRAY_SIZE(devices));

   int best_fd = -1;
   int best_rank = INT_MAX;
   for (int i = 0; i < count && best_rank > 0; i++) {
      const drmDevicePtr dev = devices[i];

      if (dev->bustype != DRM_BUS_PLATFORM ||
          !(dev->available_nodes & (1 << DRM_NODE_PRIMARY)))
         continue;

      /* The GPU's own primary node has no KMS. Opening a primary node can
       * make the opener DRM master, so it is not opened for nothing.
       */
      struct stat st;
      if (pdev->drm.primary_rdev &&
          stat(dev->nodes[DRM_NODE_PRIMARY], &st) == 0 &&
          st.st_rdev == pdev->drm.primary_rdev)
         continue;

      int fd = open(dev->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);
      if (fd < 0)
         continue;

      const int rank = panvk_kms_display_rank(fd, need_output);
      if (rank >= 0 && rank < best_rank) {
         if (best_fd >= 0)
            close(best_fd);
         best_fd = fd;
         best_rank = rank;
      } else {
         close(fd);
      }
   }

   drmFreeDevices(devices, count);

   return best_fd;
}
#endif

VkResult
panvk_wsi_init(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);
   VkResult result;

   physical_device->wsi_display.fd = -1;
   physical_device->wsi_display.dumb_buffers = false;

#ifdef VK_USE_PLATFORM_DISPLAY_KHR
   /* VK_EXT_acquire_drm_display depends on VK_KHR_display. */
   if (instance->vk.enabled_extensions.KHR_display) {
      physical_device->wsi_display.fd = panvk_wsi_open_display_device(
         physical_device,
         !instance->vk.enabled_extensions.EXT_acquire_drm_display);
   }

   if (physical_device->wsi_display.fd >= 0 &&
       instance->drirc.misc.wsi_dumb_buffers) {
      const int fd = physical_device->wsi_display.fd;
      uint64_t dumb = 0, prime = 0;

      physical_device->wsi_display.dumb_buffers =
         !drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &dumb) && dumb &&
         !drmGetCap(fd, DRM_CAP_PRIME, &prime) &&
         (prime & DRM_PRIME_CAP_EXPORT);
   }
#endif

   /* The display WSI keeps this fd only when it is DRM master here. It drops
    * master at once and takes it again while a display swapchain exists, so
    * that other clients can become master in between.
    */
   result = wsi_device_init(&physical_device->wsi_device,
                            panvk_physical_device_to_handle(physical_device),
                            panvk_wsi_proc_addr, &instance->vk.alloc,
                            physical_device->wsi_display.fd,
                            &instance->drirc.options,
                            &(struct wsi_device_options){.sw_device = false});
   if (result != VK_SUCCESS) {
      if (physical_device->wsi_display.fd >= 0)
         close(physical_device->wsi_display.fd);
      physical_device->wsi_display.fd = -1;
      return result;
   }

   physical_device->wsi_device.supports_modifiers = true;
   physical_device->wsi_device.can_present_on_device =
      panvk_can_present_on_device;

   physical_device->vk.wsi_device = &physical_device->wsi_device;

   return VK_SUCCESS;
}

void
panvk_wsi_finish(struct panvk_physical_device *physical_device)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);

   physical_device->vk.wsi_device = NULL;
   wsi_device_finish(&physical_device->wsi_device, &instance->vk.alloc);

   if (physical_device->wsi_display.fd >= 0)
      close(physical_device->wsi_display.fd);
   physical_device->wsi_display.fd = -1;
}

/* A dumb buffer is memory that its display device can always scan out,
 * whatever the IOMMU and contiguity needs of the display controller are.
 * The buffer is exported as a dma-buf and imported into the GPU driver;
 * the display WSI later imports the same dma-buf back into the display
 * device, which finds its own object. The dma-buf holds a reference on the
 * object, so the dumb handle is closed right after the export.
 *
 * Same scheme as v3dv's device_alloc_for_wsi() (rows of one page) and pvr's
 * display buffers (handle closed after the export).
 */
struct pan_kmod_bo *
panvk_wsi_alloc_display_bo(struct panvk_device *device, uint64_t size)
{
   const struct panvk_physical_device *pdev =
      to_panvk_physical_device(device->vk.physical);
   const int fd = pdev->wsi_display.fd;
   const uint32_t row_size = 4096;

   assert(pdev->wsi_display.dumb_buffers && fd >= 0);

   if (DIV_ROUND_UP(size, row_size) > UINT32_MAX) {
      errno = EINVAL;
      return NULL;
   }

   struct drm_mode_create_dumb create = {
      .width = row_size / 4,
      .height = DIV_ROUND_UP(size, row_size),
      .bpp = 32,
   };
   if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create))
      return NULL;

   int prime_fd = -1;
   int ret = drmPrimeHandleToFD(fd, create.handle, DRM_CLOEXEC | DRM_RDWR,
                                &prime_fd);

   struct drm_mode_destroy_dumb destroy = {.handle = create.handle};
   drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);

   if (ret)
      return NULL;

   struct pan_kmod_bo *bo = pan_kmod_bo_import(device->kmod.dev, prime_fd);
   close(prime_fd);

   if (bo && pan_kmod_bo_size(bo) < size) {
      pan_kmod_bo_put(bo);
      errno = EINVAL;
      bo = NULL;
   }

   return bo;
}
