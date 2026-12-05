/*
 * Copyright (C) 2021 Icecream95
 * Copyright (C) 2019 Google LLC
 * Copyright (C) 2024 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include "drm-shim/drm_shim.h"
#include "drm-uapi/panfrost_drm.h"
#include "drm-uapi/panthor_drm.h"

#include "util/os_misc.h"
#include "util/os_mman.h"
#include "util/os_time.h"
#include "util/u_debug.h"
#include "util/u_math.h"

/* Default GPU ID if PAN_GPU_ID is not set. This defaults to Mali-G52. */
#define PAN_GPU_ID_DEFAULT (0x7212)

/* Minor version of the panfrost uAPI the shim answers as. */
static unsigned panfrost_minor;

struct panfrost_shim_bo {
   struct shim_bo base;

   /* PANFROST_BO_* flags given to CREATE_BO. */
   uint32_t flags;
};

static struct panfrost_shim_bo *
panfrost_shim_bo(struct shim_bo *bo)
{
   return (struct panfrost_shim_bo *)bo;
}

/* Fail an ioctl the way the kernel does. */
static int
pan_ioctl_error(int err)
{
   errno = err;
   return -1;
}

static uint64_t
pan_get_gpu_id(void)
{
   const char *override_version = os_get_option("PAN_GPU_ID");

   if (override_version)
      return strtol(override_version, NULL, 16);

   return PAN_GPU_ID_DEFAULT;
}

/*
 * The gpu variant is specified as a hex value after the GPU id
 * in PAN_GPU_ID, e.g. PAN_GPU_ID=ac04:4.
 */
static uint64_t
pan_get_gpu_variant(void)
{
   const char *override_version = os_get_option("PAN_GPU_ID");

   if (override_version) {
      const char *sep = strchr(override_version, ':');
      if (sep)
         return strtol(sep+1, NULL, 16);
   }
   return 0;
}

/*
 * TEXTURE_FEATURES_<i>, the compressed texture formats the GPU supports. They
 * can be set with PAN_SHIM_TEXTURE_FEATURES=<f0>[,<f1>[,<f2>[,<f3>]]] (hex
 * values) to exercise the code that depends on them; a register that is not
 * given keeps its default.
 */
static uint32_t
pan_get_texture_features(unsigned reg, uint32_t default_value)
{
   const char *str = os_get_option("PAN_SHIM_TEXTURE_FEATURES");

   for (unsigned i = 0; str && *str; i++) {
      char *end;
      uint32_t value = strtoul(str, &end, 16);

      if (i == reg && end != str)
         return value;

      str = strchr(str, ',');
      if (str)
         str++;
   }

   return default_value;
}

static int
pan_ioctl_noop(int fd, unsigned long request, void *arg)
{
   return 0;
}

/* The JM context priorities a process may use (panfrost 1.5). The kernel
 * adds HIGH for a process with CAP_SYS_NICE or one that holds a DRM master,
 * PAN_SHIM_JM_CTX_PRIORITIES sets the mask to report.
 */
static uint64_t
pan_get_allowed_jm_ctx_priorities(void)
{
   return debug_get_num_option("PAN_SHIM_JM_CTX_PRIORITIES",
                               BITFIELD_BIT(PANFROST_JM_CTX_PRIORITY_LOW) |
                                  BITFIELD_BIT(PANFROST_JM_CTX_PRIORITY_MEDIUM));
}

static int
panfrost_ioctl_get_param(int fd, unsigned long request, void *arg)
{
   struct drm_panfrost_get_param *gp = arg;

   switch (gp->param) {
   case DRM_PANFROST_PARAM_GPU_PROD_ID: {
      gp->value = pan_get_gpu_id();
      return 0;
   }

   case DRM_PANFROST_PARAM_SHADER_PRESENT:
      /* Assume an MP4 GPU */
      gp->value = 0xF;
      return 0;
   case DRM_PANFROST_PARAM_L2_FEATURES:
      gp->value = 0x7120306;
      return 0;
   case DRM_PANFROST_PARAM_TILER_FEATURES:
      gp->value = 0x809;
      return 0;
   case DRM_PANFROST_PARAM_TEXTURE_FEATURES0:
   case DRM_PANFROST_PARAM_TEXTURE_FEATURES1:
   case DRM_PANFROST_PARAM_TEXTURE_FEATURES2:
   case DRM_PANFROST_PARAM_TEXTURE_FEATURES3:
      /* Allow all compressed textures by default */
      gp->value = pan_get_texture_features(
         gp->param - DRM_PANFROST_PARAM_TEXTURE_FEATURES0, ~0u);
      return 0;
   case DRM_PANFROST_PARAM_GPU_REVISION:
   case DRM_PANFROST_PARAM_THREAD_TLS_ALLOC:
   case DRM_PANFROST_PARAM_AFBC_FEATURES:
   case DRM_PANFROST_PARAM_THREAD_FEATURES:
   case DRM_PANFROST_PARAM_MEM_FEATURES:
      /* lazy default, but works for the purposes of drm_shim */
      gp->value = 0x0;
      return 0;
   case DRM_PANFROST_PARAM_MMU_FEATURES:
      /* default for most hardware so far */
      gp->value = 0x00280030;
      return 0;
   case DRM_PANFROST_PARAM_MAX_THREADS:
   case DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ:
      gp->value = 256;
      return 0;
   case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP:
      /* Nothing runs here, but time passes. */
      gp->value = os_time_get_nano();
      return 0;
   case DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP_FREQUENCY:
      gp->value = 1000000000;
      return 0;
   case DRM_PANFROST_PARAM_ALLOWED_JM_CTX_PRIORITIES:
      if (panfrost_minor < 5)
         break;
      gp->value = pan_get_allowed_jm_ctx_priorities();
      return 0;
   case DRM_PANFROST_PARAM_SELECTED_COHERENCY:
      if (panfrost_minor < 6)
         break;
      /* Not IO-coherent, unless PAN_SHIM_SELECTED_COHERENCY gives another
       * DRM_PANFROST_GPU_COHERENCY_* value. */
      gp->value = debug_get_num_option("PAN_SHIM_SELECTED_COHERENCY",
                                       DRM_PANFROST_GPU_COHERENCY_NONE);
      return 0;
   default:
      break;
   }

   fprintf(stderr, "Unknown DRM_IOCTL_PANFROST_GET_PARAM %d\n", gp->param);
   return -1;
}

static int
panfrost_ioctl_create_bo(int fd, unsigned long request, void *arg)
{
   struct drm_panfrost_create_bo *create = arg;
   uint32_t valid_flags = 0;

   /* The flags the kernel of this version accepts: 1.1 added HEAP and
    * NOEXEC, 1.6 WB_MMAP. */
   if (panfrost_minor >= 1)
      valid_flags |= PANFROST_BO_NOEXEC | PANFROST_BO_HEAP;
   if (panfrost_minor >= 6)
      valid_flags |= PANFROST_BO_WB_MMAP;

   if (!create->size || create->pad || (create->flags & ~valid_flags))
      return pan_ioctl_error(EINVAL);

   /* A heap is neither executable nor mapped write-back. */
   if ((create->flags & PANFROST_BO_HEAP) &&
       (!(create->flags & PANFROST_BO_NOEXEC) ||
        (create->flags & PANFROST_BO_WB_MMAP)))
      return pan_ioctl_error(EINVAL);

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);
   struct panfrost_shim_bo *bo = calloc(1, sizeof(*bo));
   size_t size = align_uintptr(create->size, 4096);

   drm_shim_bo_init(&bo->base, size);
   bo->flags = create->flags;

   create->handle = drm_shim_bo_get_handle(shim_fd, &bo->base);
   create->offset = bo->base.mem_addr;

   drm_shim_bo_put(&bo->base);

   return 0;
}

static int
panfrost_ioctl_mmap_bo(int fd, unsigned long request, void *arg)
{
   struct drm_panfrost_mmap_bo *mmap_bo = arg;

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);
   struct shim_bo *bo = drm_shim_bo_lookup(shim_fd, mmap_bo->handle);

   mmap_bo->offset = drm_shim_bo_get_mmap_offset(shim_fd, bo);

   drm_shim_bo_put(bo);

   return 0;
}

static int
panfrost_ioctl_jm_ctx_create(int fd, unsigned long request, void *arg)
{
   struct drm_panfrost_jm_ctx_create *create = arg;
   static uint32_t next_handle = 1;

   if (create->priority > PANFROST_JM_CTX_PRIORITY_HIGH) {
      errno = EINVAL;
      return -1;
   }

   if (!(pan_get_allowed_jm_ctx_priorities() &
         BITFIELD_BIT(create->priority))) {
      errno = EACCES;
      return -1;
   }

   /* Handle 0 is the context every file gets by default. */
   create->handle = next_handle++;

   return 0;
}

static int
panfrost_ioctl_madvise(int fd, unsigned long request, void *arg)
{
   struct drm_panfrost_madvise *madvise = arg;

   madvise->retained = 1;

   return 0;
}

/* 1.6: CPU cache maintenance of write-back mappings. Nothing is cached on
 * the shim side, so only check the operations the way the kernel does. */
static int
panfrost_ioctl_sync_bo(int fd, unsigned long request, void *arg)
{
   struct drm_panfrost_sync_bo *sync = arg;
   const struct drm_panfrost_bo_sync_op *ops =
      (const struct drm_panfrost_bo_sync_op *)(uintptr_t)sync->ops;

   if (panfrost_minor < 6 || sync->pad)
      return pan_ioctl_error(EINVAL);

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);

   for (uint32_t i = 0; i < sync->op_count; i++) {
      struct shim_bo *bo = drm_shim_bo_lookup(shim_fd, ops[i].handle);
      if (!bo)
         return pan_ioctl_error(ENOENT);

      uint64_t end = (uint64_t)ops[i].offset + ops[i].size;
      bool valid =
         end <= UINT32_MAX && end <= bo->size &&
         (ops[i].type == PANFROST_BO_SYNC_CPU_CACHE_FLUSH ||
          ops[i].type == PANFROST_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE);

      drm_shim_bo_put(bo);

      if (!valid)
         return pan_ioctl_error(EINVAL);
   }

   return 0;
}

/* 1.6: the flags a BO was created with. The shim cannot import BOs, so
 * none of them is reported as imported. */
static int
panfrost_ioctl_query_bo_info(int fd, unsigned long request, void *arg)
{
   struct drm_panfrost_query_bo_info *info = arg;

   if (panfrost_minor < 6)
      return pan_ioctl_error(EINVAL);

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);
   struct shim_bo *bo = drm_shim_bo_lookup(shim_fd, info->handle);

   if (!bo)
      return pan_ioctl_error(ENOENT);

   info->create_flags = panfrost_shim_bo(bo)->flags;
   info->extra_flags = 0;
   info->pad = 0;

   drm_shim_bo_put(bo);

   return 0;
}

static ioctl_fn_t panfrost_driver_ioctls[] = {
   [DRM_PANFROST_SUBMIT] = pan_ioctl_noop,
   [DRM_PANFROST_WAIT_BO] = pan_ioctl_noop,
   [DRM_PANFROST_CREATE_BO] = panfrost_ioctl_create_bo,
   [DRM_PANFROST_MMAP_BO] = panfrost_ioctl_mmap_bo,
   [DRM_PANFROST_GET_PARAM] = panfrost_ioctl_get_param,
   [DRM_PANFROST_GET_BO_OFFSET] = pan_ioctl_noop,
   [DRM_PANFROST_PERFCNT_ENABLE] = pan_ioctl_noop,
   [DRM_PANFROST_PERFCNT_DUMP] = pan_ioctl_noop,
   [DRM_PANFROST_MADVISE] = panfrost_ioctl_madvise,
   [DRM_PANFROST_SET_LABEL_BO] = pan_ioctl_noop,
   [DRM_PANFROST_JM_CTX_CREATE] = panfrost_ioctl_jm_ctx_create,
   [DRM_PANFROST_JM_CTX_DESTROY] = pan_ioctl_noop,
   [DRM_PANFROST_SYNC_BO] = panfrost_ioctl_sync_bo,
   [DRM_PANFROST_QUERY_BO_INFO] = panfrost_ioctl_query_bo_info,
};

static int
panthor_ioctl_dev_query(int fd, unsigned long request, void *arg)
{
   struct drm_panthor_dev_query *dev_query = arg;

   switch (dev_query->type) {
   case DRM_PANTHOR_DEV_QUERY_GPU_INFO: {
      struct drm_panthor_gpu_info *gpu_info =
         (struct drm_panthor_gpu_info *)(uintptr_t)dev_query->pointer;

      gpu_info->gpu_id = pan_get_gpu_id() << 16;
      gpu_info->gpu_rev = 0;

      /* for some reason the variant is in the bottom 8 bits of
       * the core_features */
      gpu_info->core_features = pan_get_gpu_variant();

      /* Dumped from a G610 */
      gpu_info->csf_id = 0x40a0412;
      gpu_info->l2_features = 0x7120306;
      gpu_info->tiler_features = 0x809;
      gpu_info->mem_features = 0x301;
      gpu_info->mmu_features = 0x2830;
      gpu_info->thread_features = 0x4010000;
      gpu_info->max_threads = 2048;
      gpu_info->thread_max_workgroup_size = 1024;
      gpu_info->thread_max_barrier_size = 1024;
      gpu_info->coherency_features = 0;
      for (unsigned i = 0; i < ARRAY_SIZE(gpu_info->texture_features); i++) {
         gpu_info->texture_features[i] =
            pan_get_texture_features(i, i == 0 ? 0xc1ffff9e : 0);
      }
      gpu_info->as_present = 0xff;
      gpu_info->shader_present = 0x50005;
      gpu_info->l2_present = 1;
      gpu_info->tiler_present = 1;
      return 0;
   }
   case DRM_PANTHOR_DEV_QUERY_CSIF_INFO: {
      struct drm_panthor_csif_info *csif_info =
         (struct drm_panthor_csif_info *)(uintptr_t)dev_query->pointer;

      unsigned arch = pan_get_gpu_id() >> 12;

      csif_info->csg_slot_count = 8;
      csif_info->cs_slot_count = 8;
      csif_info->cs_reg_count = arch >= 12 ? 128 : 96;
      csif_info->scoreboard_slot_count = arch >= 11 ? 16 : 8;
      csif_info->unpreserved_cs_reg_count = 4;
      return 0;
   }
   case DRM_PANTHOR_DEV_QUERY_TIMESTAMP_INFO: {
      struct drm_panthor_timestamp_info *timestamp_info =
         (struct drm_panthor_timestamp_info *)(uintptr_t)dev_query->pointer;

      /* Noop values */
      timestamp_info->timestamp_frequency = 0;
      timestamp_info->current_timestamp = 0;
      timestamp_info->timestamp_offset = 0;

      return 0;
   }
   case DRM_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO: {
      struct drm_panthor_group_priorities_info *priorities_info =
         (struct drm_panthor_group_priorities_info *)(uintptr_t)dev_query->pointer;

      /* Default values */
      priorities_info->allowed_mask =
         BITFIELD_BIT(PANTHOR_GROUP_PRIORITY_LOW) | BITFIELD_BIT(PANTHOR_GROUP_PRIORITY_MEDIUM);

      return 0;
   }
   default:
      fprintf(stderr, "Unknown DRM_IOCTL_PANTHOR_DEV_QUERY %d\n",
              dev_query->type);
      return -1;
   }

   return 0;
}

static int
panthor_ioctl_bo_create(int fd, unsigned long request, void *arg)
{
   struct drm_panthor_bo_create *bo_create = arg;

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);
   struct shim_bo *bo = calloc(1, sizeof(*bo));
   size_t size = align_uintptr(bo_create->size, 4096);

   drm_shim_bo_init(bo, size);

   bo_create->handle = drm_shim_bo_get_handle(shim_fd, bo);

   drm_shim_bo_put(bo);

   return 0;
}

static int
panthor_ioctl_bo_mmap_offset(int fd, unsigned long request, void *arg)
{
   struct drm_panthor_bo_mmap_offset *mmap_offset = arg;

   struct shim_fd *shim_fd = drm_shim_fd_lookup(fd);
   struct shim_bo *bo = drm_shim_bo_lookup(shim_fd, mmap_offset->handle);

   mmap_offset->offset = drm_shim_bo_get_mmap_offset(shim_fd, bo);

   drm_shim_bo_put(bo);

   return 0;
}

static ioctl_fn_t panthor_driver_ioctls[] = {
   [DRM_PANTHOR_DEV_QUERY] = panthor_ioctl_dev_query,
   [DRM_PANTHOR_VM_CREATE] = pan_ioctl_noop,
   [DRM_PANTHOR_VM_DESTROY] = pan_ioctl_noop,
   [DRM_PANTHOR_VM_BIND] = pan_ioctl_noop,
   [DRM_PANTHOR_VM_GET_STATE] = pan_ioctl_noop,
   [DRM_PANTHOR_BO_CREATE] = panthor_ioctl_bo_create,
   [DRM_PANTHOR_BO_MMAP_OFFSET] = panthor_ioctl_bo_mmap_offset,
   [DRM_PANTHOR_GROUP_CREATE] = pan_ioctl_noop,
   [DRM_PANTHOR_GROUP_DESTROY] = pan_ioctl_noop,
   [DRM_PANTHOR_GROUP_SUBMIT] = pan_ioctl_noop,
   [DRM_PANTHOR_GROUP_GET_STATE] = pan_ioctl_noop,
   [DRM_PANTHOR_TILER_HEAP_CREATE] = pan_ioctl_noop,
   [DRM_PANTHOR_TILER_HEAP_DESTROY] = pan_ioctl_noop,
};

static void *flush_id_mmap;

static void *
panthor_iomem_mmap(size_t size, int prot, int flags, off64_t offset)
{
   switch (offset) {
   case DRM_PANTHOR_USER_FLUSH_ID_MMIO_OFFSET:
      if (prot != PROT_READ || flags != MAP_SHARED || size != getpagesize())
         return MAP_FAILED;

      return flush_id_mmap;

   default:
      return MAP_FAILED;
   }
}

void
drm_shim_driver_init(void)
{
   uint64_t gpu_id = pan_get_gpu_id();
   bool is_csf_based = (gpu_id >> 12) > 9;

   /* panfrost uses the DRM version to expose features, instead of getparam. */
   shim_device.version_major = 1;
   shim_device.version_patchlevel = 0;

   if (is_csf_based) {
      shim_device.version_minor = 2;
      shim_device.driver_ioctls = panthor_driver_ioctls;
      shim_device.driver_ioctl_count = ARRAY_SIZE(panthor_driver_ioctls);

      flush_id_mmap = os_mmap(NULL, getpagesize(), PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, 0, 0);
      assert(flush_id_mmap != MAP_FAILED);
      memset(flush_id_mmap, 0, getpagesize());

      drm_shim_init_iomem_region(DRM_PANTHOR_USER_MMIO_OFFSET, getpagesize(),
                                 panthor_iomem_mmap);

      drm_shim_platform_device_setup("panthor", "/soc/mali", "arm,mali-valhall-csf");
   } else {
      /* 1.1 unless PAN_SHIM_DRIVER_MINOR asks for a later panfrost: 1.3 has
       * the GPU timestamp (the two SYSTEM_TIMESTAMP parameters and
       * PANFROST_JD_REQ_CYCLE_COUNT, which a submission that goes nowhere
       * accepts as it is), 1.4 BO labels, 1.5 JM contexts and their
       * priorities (ALLOWED_JM_CTX_PRIORITIES) and 1.6 write-back mappings
       * (WB_MMAP, SYNC_BO, QUERY_BO_INFO and the SELECTED_COHERENCY
       * parameter). */
      panfrost_minor = debug_get_num_option("PAN_SHIM_DRIVER_MINOR", 1);
      shim_device.version_minor = panfrost_minor;
      shim_device.driver_ioctls = panfrost_driver_ioctls;
      shim_device.driver_ioctl_count = ARRAY_SIZE(panfrost_driver_ioctls);

      drm_shim_platform_device_setup("panfrost", "/soc/mali", "arm,mali-t860");
   }
}
