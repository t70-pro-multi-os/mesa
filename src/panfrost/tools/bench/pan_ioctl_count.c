/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/* LD_PRELOAD library counting the DRM ioctls and DRM mmap()/munmap() calls
 * of a process, see pan_ioctl_count.h. It forwards every call to the next
 * definition (libc, or the drm-shim when that is preloaded after it), so it
 * works the same on the drm-shim and on the device:
 *
 *    LD_PRELOAD=libpan_ioctl_count.so:libpanfrost_noop_drm_shim.so prog
 *
 * PAN_IOCTL_COUNT_REPORT=1 prints the totals to stderr at exit.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <time.h>

#include "pan_ioctl_count.h"

#define EXPORT __attribute__((visibility("default")))

/* The DRM ioctl type, DRM_IOCTL_BASE in drm.h. */
#define DRM_TYPE 'd'

#define MAX_FDS     4096
#define MAP_SLOTS   (1u << 16)

typedef int (*ioctl_fn)(int, unsigned long, ...);
typedef void *(*mmap_fn)(void *, size_t, int, int, int, off_t);
typedef int (*munmap_fn)(void *, size_t);
typedef int (*close_fn)(int);

static ioctl_fn real_ioctl;
static mmap_fn real_mmap;
static mmap_fn real_mmap64;
static munmap_fn real_munmap;
static close_fn real_close;
static pthread_once_t init_once = PTHREAD_ONCE_INIT;

static _Atomic uint64_t calls[PAN_IOCTL_COUNT_NR];
static _Atomic uint64_t ns[PAN_IOCTL_COUNT_NR];
static _Atomic uint64_t mmaps, mmap_bytes, munmaps;

/* File descriptors that received a DRM ioctl. */
static _Atomic bool drm_fd[MAX_FDS];

/* Start addresses of live DRM mappings, open addressing; 0 = empty,
 * 1 = deleted. */
static uintptr_t maps[MAP_SLOTS];
static pthread_mutex_t maps_lock = PTHREAD_MUTEX_INITIALIZER;

static void
init(void)
{
   real_ioctl = (ioctl_fn)dlsym(RTLD_NEXT, "ioctl");
   real_mmap = (mmap_fn)dlsym(RTLD_NEXT, "mmap");
   real_mmap64 = (mmap_fn)dlsym(RTLD_NEXT, "mmap64");
   real_munmap = (munmap_fn)dlsym(RTLD_NEXT, "munmap");
   real_close = (close_fn)dlsym(RTLD_NEXT, "close");
   if (!real_mmap64)
      real_mmap64 = real_mmap;
}

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static unsigned
map_hash(uintptr_t addr)
{
   return (unsigned)((addr >> 12) * 2654435761u) & (MAP_SLOTS - 1);
}

static void
map_insert(uintptr_t addr)
{
   pthread_mutex_lock(&maps_lock);
   unsigned h = map_hash(addr);
   for (unsigned i = 0; i < MAP_SLOTS; i++) {
      unsigned s = (h + i) & (MAP_SLOTS - 1);
      if (maps[s] <= 1 || maps[s] == addr) {
         maps[s] = addr;
         break;
      }
   }
   pthread_mutex_unlock(&maps_lock);
}

static bool
map_remove(uintptr_t addr)
{
   bool found = false;

   pthread_mutex_lock(&maps_lock);
   unsigned h = map_hash(addr);
   for (unsigned i = 0; i < MAP_SLOTS; i++) {
      unsigned s = (h + i) & (MAP_SLOTS - 1);
      if (maps[s] == 0)
         break;
      if (maps[s] == addr) {
         maps[s] = 1;
         found = true;
         break;
      }
   }
   pthread_mutex_unlock(&maps_lock);
   return found;
}

static bool
is_drm_fd(int fd)
{
   return fd >= 0 && fd < MAX_FDS && atomic_load(&drm_fd[fd]);
}

EXPORT int
ioctl(int fd, unsigned long request, ...)
{
   va_list ap;
   va_start(ap, request);
   void *arg = va_arg(ap, void *);
   va_end(ap);

   pthread_once(&init_once, init);

   if (_IOC_TYPE(request) != DRM_TYPE)
      return real_ioctl(fd, request, arg);

   if (fd >= 0 && fd < MAX_FDS)
      atomic_store(&drm_fd[fd], true);

   uint64_t t0 = now_ns();
   int ret = real_ioctl(fd, request, arg);
   uint64_t t1 = now_ns();

   unsigned nr = _IOC_NR(request);
   atomic_fetch_add(&calls[nr], 1);
   atomic_fetch_add(&ns[nr], t1 - t0);
   return ret;
}

static void *
count_mmap(mmap_fn fn, void *addr, size_t len, int prot, int flags, int fd,
           off_t off)
{
   void *ret = fn(addr, len, prot, flags, fd, off);

   if (ret != MAP_FAILED && is_drm_fd(fd)) {
      atomic_fetch_add(&mmaps, 1);
      atomic_fetch_add(&mmap_bytes, len);
      map_insert((uintptr_t)ret);
   }

   return ret;
}

EXPORT void *
mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
   pthread_once(&init_once, init);
   return count_mmap(real_mmap, addr, len, prot, flags, fd, off);
}

EXPORT void *
mmap64(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
   pthread_once(&init_once, init);
   return count_mmap(real_mmap64, addr, len, prot, flags, fd, off);
}

EXPORT int
munmap(void *addr, size_t len)
{
   pthread_once(&init_once, init);

   if (map_remove((uintptr_t)addr))
      atomic_fetch_add(&munmaps, 1);

   return real_munmap(addr, len);
}

/* A descriptor number that gets reused for another file must not count as
 * a DRM one. */
EXPORT int
close(int fd)
{
   pthread_once(&init_once, init);

   if (fd >= 0 && fd < MAX_FDS)
      atomic_store(&drm_fd[fd], false);

   return real_close(fd);
}

EXPORT void
pan_ioctl_count_snapshot(struct pan_ioctl_counts *out)
{
   for (unsigned i = 0; i < PAN_IOCTL_COUNT_NR; i++) {
      out->calls[i] = atomic_load(&calls[i]);
      out->ns[i] = atomic_load(&ns[i]);
   }
   out->mmaps = atomic_load(&mmaps);
   out->mmap_bytes = atomic_load(&mmap_bytes);
   out->munmaps = atomic_load(&munmaps);
}

__attribute__((destructor)) static void
report(void)
{
   const char *env = getenv("PAN_IOCTL_COUNT_REPORT");
   if (!env || !strcmp(env, "0"))
      return;

   struct pan_ioctl_counts c;
   pan_ioctl_count_snapshot(&c);

   for (unsigned i = 0; i < PAN_IOCTL_COUNT_NR; i++) {
      if (!c.calls[i])
         continue;

      const char *name = pan_ioctl_count_name(i);
      if (name)
         fprintf(stderr, "pan_ioctl_count: %-24s", name);
      else
         fprintf(stderr, "pan_ioctl_count: nr 0x%02x%14s", i, "");
      fprintf(stderr, " %10llu calls %12.3f ms\n",
              (unsigned long long)c.calls[i], c.ns[i] / 1e6);
   }
   fprintf(stderr, "pan_ioctl_count: %-24s %10llu calls %12.1f MiB\n",
           "mmap", (unsigned long long)c.mmaps, c.mmap_bytes / 1048576.0);
   fprintf(stderr, "pan_ioctl_count: %-24s %10llu calls\n", "munmap",
           (unsigned long long)c.munmaps);
}
