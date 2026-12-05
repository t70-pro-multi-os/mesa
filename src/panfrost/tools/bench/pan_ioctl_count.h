/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/* Counters of libpan_ioctl_count.so, an LD_PRELOAD library that counts the
 * DRM ioctls of a process (by ioctl number, with the time spent in each) and
 * the mmap()/munmap() calls on DRM file descriptors. A benchmark looks the
 * snapshot function up with dlsym(RTLD_DEFAULT, PAN_IOCTL_COUNT_SNAPSHOT) and
 * reads it around the part it measures; without the library loaded the
 * lookup fails and the benchmark reports no counts.
 */

#ifndef PAN_IOCTL_COUNT_H
#define PAN_IOCTL_COUNT_H

#include <stdint.h>

#define PAN_IOCTL_COUNT_NR       256
#define PAN_IOCTL_COUNT_SNAPSHOT "pan_ioctl_count_snapshot"

/* DRM driver ioctls start at DRM_COMMAND_BASE. */
#define PAN_IOCTL_COUNT_DRIVER_BASE 0x40

struct pan_ioctl_counts {
   /* DRM ioctls ('d' type) by _IOC_NR() of the request. */
   uint64_t calls[PAN_IOCTL_COUNT_NR];
   uint64_t ns[PAN_IOCTL_COUNT_NR];

   /* mmap() of a file descriptor that received a DRM ioctl, and munmap() of
    * a range such a call returned. */
   uint64_t mmaps;
   uint64_t mmap_bytes;
   uint64_t munmaps;
};

typedef void (*pan_ioctl_count_snapshot_fn)(struct pan_ioctl_counts *out);

/* Name of a DRM ioctl number as the panfrost (JM) kernel driver and the DRM
 * core define it, without the DRM_IOCTL_ prefix. NULL for numbers that have
 * no name here. */
static inline const char *
pan_ioctl_count_name(unsigned nr)
{
   switch (nr) {
   case 0x00: return "VERSION";
   case 0x09: return "GEM_CLOSE";
   case 0x0c: return "GET_CAP";
   case 0x0d: return "SET_CLIENT_CAP";
   case 0x2d: return "PRIME_HANDLE_TO_FD";
   case 0x2e: return "PRIME_FD_TO_HANDLE";
   case 0xbf: return "SYNCOBJ_CREATE";
   case 0xc0: return "SYNCOBJ_DESTROY";
   case 0xc1: return "SYNCOBJ_HANDLE_TO_FD";
   case 0xc2: return "SYNCOBJ_FD_TO_HANDLE";
   case 0xc3: return "SYNCOBJ_WAIT";
   case 0xc4: return "SYNCOBJ_RESET";
   case 0xc5: return "SYNCOBJ_SIGNAL";
   case 0xca: return "SYNCOBJ_TIMELINE_WAIT";
   case 0xcb: return "SYNCOBJ_QUERY";
   case 0xcc: return "SYNCOBJ_TRANSFER";
   case 0xcd: return "SYNCOBJ_TIMELINE_SIGNAL";
   case 0x40: return "PANFROST_SUBMIT";
   case 0x41: return "PANFROST_WAIT_BO";
   case 0x42: return "PANFROST_CREATE_BO";
   case 0x43: return "PANFROST_MMAP_BO";
   case 0x44: return "PANFROST_GET_PARAM";
   case 0x45: return "PANFROST_GET_BO_OFFSET";
   case 0x46: return "PANFROST_PERFCNT_ENABLE";
   case 0x47: return "PANFROST_PERFCNT_DUMP";
   case 0x48: return "PANFROST_MADVISE";
   case 0x49: return "PANFROST_SET_LABEL_BO";
   case 0x4a: return "PANFROST_JM_CTX_CREATE";
   case 0x4b: return "PANFROST_JM_CTX_DESTROY";
   case 0x4c: return "PANFROST_SYNC_BO";
   case 0x4d: return "PANFROST_QUERY_BO_INFO";
   default: return NULL;
   }
}

#endif
