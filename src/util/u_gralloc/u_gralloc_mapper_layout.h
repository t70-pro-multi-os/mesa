// SPDX-License-Identifier: MIT

#ifndef U_GRALLOC_MAPPER_LAYOUT_H
#define U_GRALLOC_MAPPER_LAYOUT_H

#include <algorithm>
#include <cerrno>
#include <climits>
#include <vector>

#include <aidl/android/hardware/graphics/common/PlaneLayout.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/vfs.h>

#include "u_gralloc.h"
#include "util/log.h"

inline int
u_gralloc_mapper_get_plane_info(
   const native_handle_t *handle,
   const std::vector<aidl::android::hardware::graphics::common::PlaneLayout> &layouts,
   struct u_gralloc_buffer_basic_info *out)
{
   if (layouts.empty() || layouts.size() > ARRAY_SIZE(out->fds)) {
      mesa_logw("Gralloc reported an invalid DMA-BUF plane count (%zu)",
                layouts.size());
      return -EINVAL;
   }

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

   for (size_t i = 0, fd_index = 0; i < layouts.size(); i++) {
      const auto &plane = layouts[i];
      if (i > 0 && plane.offsetInBytes == 0)
         fd_index++;

      const auto &data = data_fds[fd_index];
      if (plane.offsetInBytes >= data.info.st_size ||
          plane.totalSizeInBytes > data.info.st_size - plane.offsetInBytes) {
         mesa_logw("Gralloc plane %zu extends past its DMA-BUF", i);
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
