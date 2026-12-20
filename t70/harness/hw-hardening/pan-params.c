/*
 * pan-params: print what the panfrost kernel driver reports about the GPU
 * (every DRM_PANFROST_PARAM_*, TEXTURE_FEATURES included), and the driver
 * version.
 *
 *   pan-params [/dev/dri/renderDN]
 *
 * Without an argument, the first render node whose driver is "panfrost".
 * A parameter the kernel does not know is printed as "unknown".
 *
 * SPDX-License-Identifier: MIT
 */
#include <fcntl.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <drm.h>

#include "drm-uapi/panfrost_drm.h"

static const char *const names[] = {
   "GPU_PROD_ID", "GPU_REVISION", "SHADER_PRESENT", "TILER_PRESENT",
   "L2_PRESENT", "STACK_PRESENT", "AS_PRESENT", "JS_PRESENT",
   "L2_FEATURES", "CORE_FEATURES", "TILER_FEATURES", "MEM_FEATURES",
   "MMU_FEATURES", "THREAD_FEATURES", "MAX_THREADS",
   "THREAD_MAX_WORKGROUP_SZ", "THREAD_MAX_BARRIER_SZ", "COHERENCY_FEATURES",
   "TEXTURE_FEATURES0", "TEXTURE_FEATURES1", "TEXTURE_FEATURES2",
   "TEXTURE_FEATURES3", "JS_FEATURES0", "JS_FEATURES1", "JS_FEATURES2",
   "JS_FEATURES3", "JS_FEATURES4", "JS_FEATURES5", "JS_FEATURES6",
   "JS_FEATURES7", "JS_FEATURES8", "JS_FEATURES9", "JS_FEATURES10",
   "JS_FEATURES11", "JS_FEATURES12", "JS_FEATURES13", "JS_FEATURES14",
   "JS_FEATURES15", "NR_CORE_GROUPS", "THREAD_TLS_ALLOC", "AFBC_FEATURES",
   "SYSTEM_TIMESTAMP", "SYSTEM_TIMESTAMP_FREQUENCY",
   "ALLOWED_JM_CTX_PRIORITIES", "SELECTED_COHERENCY",
};

static int
open_panfrost(const char *path, char *name, size_t name_size)
{
   int fd = open(path, O_RDWR | O_CLOEXEC);
   if (fd < 0)
      return -1;

   struct drm_version v = {.name = name, .name_len = name_size - 1};
   memset(name, 0, name_size);
   if (ioctl(fd, DRM_IOCTL_VERSION, &v) || strcmp(name, "panfrost")) {
      close(fd);
      return -1;
   }
   printf("node: %s, driver %s %d.%d.%d\n", path, name, v.version_major,
          v.version_minor, v.version_patchlevel);
   return fd;
}

int
main(int argc, char **argv)
{
   char name[64];
   int fd = -1;

   if (argc > 1) {
      fd = open_panfrost(argv[1], name, sizeof(name));
   } else {
      glob_t g;
      if (!glob("/dev/dri/renderD*", 0, NULL, &g)) {
         for (size_t i = 0; i < g.gl_pathc && fd < 0; i++)
            fd = open_panfrost(g.gl_pathv[i], name, sizeof(name));
         globfree(&g);
      }
      /* The usual node numbers, for when the directory can't be listed. */
      for (unsigned n = 128; n < 136 && fd < 0; n++) {
         char path[32];
         snprintf(path, sizeof(path), "/dev/dri/renderD%u", n);
         fd = open_panfrost(path, name, sizeof(name));
      }
   }
   if (fd < 0) {
      fprintf(stderr, "pan-params: no panfrost render node\n");
      return 1;
   }

   for (unsigned p = 0; p < sizeof(names) / sizeof(names[0]); p++) {
      struct drm_panfrost_get_param gp = {.param = p};

      if (ioctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &gp))
         printf("%-28s unknown\n", names[p]);
      else
         printf("%-28s 0x%llx\n", names[p], (unsigned long long)gp.value);
   }
   close(fd);
   return 0;
}
