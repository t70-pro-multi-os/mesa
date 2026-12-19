// SPDX-License-Identifier: MIT

#ifndef U_GRALLOC_MAPPER_LAYOUT_H
#define U_GRALLOC_MAPPER_LAYOUT_H

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <climits>
#include <vector>

#include <aidl/android/hardware/graphics/common/PlaneLayout.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/vfs.h>

#include "drm-uapi/drm_fourcc.h"
#include "u_gralloc.h"
#include "util/log.h"

inline int
u_gralloc_mapper_get_plane_info(
   const struct u_gralloc_buffer_handle *hnd,
   const std::vector<aidl::android::hardware::graphics::common::PlaneLayout> &layouts,
   struct u_gralloc_buffer_basic_info *out)
{
   if (layouts.empty() || layouts.size() > ARRAY_SIZE(out->fds)) {
      mesa_logw("Gralloc reported an invalid DMA-BUF plane count (%zu)",
                layouts.size());
      return -EINVAL;
   }

   const bool validate_yuv_span = hnd->skip_allocation_metadata &&
      hnd->linear_yuv_width > 0 && hnd->linear_yuv_height > 0 &&
      layouts.size() == 3 && out->modifier == DRM_FORMAT_MOD_LINEAR &&
      (out->drm_fourcc == DRM_FORMAT_YVU420 ||
       out->drm_fourcc == DRM_FORMAT_YUV420);

   unsigned expected_fds = 1;
   for (size_t i = 0; i < layouts.size(); i++) {
      const auto &plane = layouts[i];
      if (plane.offsetInBytes < 0 || plane.offsetInBytes > INT_MAX ||
          plane.strideInBytes <= 0 || plane.strideInBytes > INT_MAX ||
          plane.totalSizeInBytes < 0) {
         mesa_logw("Gralloc reported invalid DMA-BUF layout for plane %zu", i);
         return -EINVAL;
      }

      /* A later plane starting at offset zero uses the next data DMA-BUF. */
      if (i > 0 && plane.offsetInBytes == 0)
         expected_fds++;
   }

   struct data_fd {
      int fd;
      struct stat info;
   } data_fds[ARRAY_SIZE(out->fds)];
   unsigned count = 0;
   unsigned metadata_fds = 0;
   const native_handle_t *handle = hnd->handle;
   for (int i = 0; i < handle->numFds; i++) {
      const int fd = handle->data[i];
      struct statfs fs;
      if (fstatfs(fd, &fs) != 0) {
         mesa_logw("Gralloc descriptor %d could not be inspected (errno %d)",
                   i, errno);
         return -EINVAL;
      }
      if (fs.f_type != DMA_BUF_MAGIC) {
         metadata_fds++;
         continue;
      }

      struct stat info;
      if (fstat(fd, &info) != 0) {
         mesa_logw("Gralloc DMA-BUF descriptor %d could not be inspected (errno %d)",
                   i, errno);
         return -EINVAL;
      }
      const auto same_buffer = [&info](const data_fd &previous) {
         return previous.info.st_dev == info.st_dev &&
                previous.info.st_ino == info.st_ino;
      };
      if (std::any_of(data_fds, data_fds + count, same_buffer))
         continue;

      if (count == expected_fds) {
         mesa_logw("Gralloc layout for %zu planes has more than %u DMA-BUFs",
                   layouts.size(), expected_fds);
         return -EINVAL;
      }
      data_fds[count++] = {fd, info};
   }

   if (metadata_fds)
      mesa_logd("Skipped %u non-DMA-BUF gralloc descriptors", metadata_fds);
   if (count != expected_fds) {
      mesa_logw("Gralloc layout for %zu planes requires %u DMA-BUFs, found %u",
                layouts.size(), expected_fds, count);
      return -EINVAL;
   }

   int64_t plane_end[ARRAY_SIZE(out->fds)] = {};
   for (size_t i = 0, fd_index = 0; i < layouts.size(); i++) {
      const auto &plane = layouts[i];
      if (i > 0 && plane.offsetInBytes == 0)
         fd_index++;

      const auto &data = data_fds[fd_index];
      const int64_t size = data.info.st_size;
      bool fits = plane.offsetInBytes < size;
      if (fits && validate_yuv_span) {
         /* Some mappers overreport chroma plane lengths. For clear linear
          * 8-bit YUV420 EGLImages, check the GPU-accessible rows, including pitch padding.
          */
         const int64_t width = hnd->linear_yuv_width;
         const int64_t height = hnd->linear_yuv_height;
         const int64_t samples = i ? width / 2 + width % 2 : width;
         const int64_t rows = i ? height / 2 + height % 2 : height;
         const int64_t remaining = size - plane.offsetInBytes;
         if (plane.strideInBytes < samples) {
            mesa_logw("Gralloc plane %zu has stride %" PRId64
                      " for %" PRId64 " samples", i, plane.strideInBytes, samples);
            return -EINVAL;
         }
         fits = rows <= remaining / plane.strideInBytes;
         if (fits) {
            plane_end[i] = plane.offsetInBytes + rows * plane.strideInBytes;
            for (size_t earlier = 0; earlier < i; earlier++) {
               if (out->fds[earlier] == data.fd &&
                   plane.offsetInBytes < plane_end[earlier] &&
                   layouts[earlier].offsetInBytes < plane_end[i]) {
                  mesa_logw("Gralloc linear planes %zu and %zu overlap",
                            earlier, i);
                  return -EINVAL;
               }
            }
         }
      } else if (fits) {
         fits = plane.totalSizeInBytes <= size - plane.offsetInBytes;
      }
      if (!fits) {
         mesa_logw("Gralloc plane %zu extends past its DMA-BUF "
                   "(offset %" PRId64 ", reported size %" PRId64
                   ", DMA-BUF size %" PRId64 ")", i, plane.offsetInBytes,
                   plane.totalSizeInBytes, size);
         return -EINVAL;
      }

      out->fds[i] = data.fd;
      out->offsets[i] = plane.offsetInBytes;
      out->strides[i] = plane.strideInBytes;
   }
   out->num_planes = layouts.size();
   return 0;
}

#endif
