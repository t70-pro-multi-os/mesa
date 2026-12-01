/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/*
 * GPU-side job patching for the Job Manager architectures.
 *
 * Kernels built from these helpers run as a COMPUTE job (the patcher) queued
 * ahead of the job(s) they complete. What the CPU side has to do for this to
 * work (Suppress Prefetch on the patcher, the dependency slot to use) is
 * written down in src/panfrost/vulkan/jm/panvk_cmd_jobs.h, rule 4.
 */

#pragma once

#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"

#if PAN_ARCH <= 9

/* Whether the jobs guarded by a predicate should run. The predicate is a
 * 32-bit value in memory: the jobs run if it is non-zero, or if it is zero
 * when the predicate is inverted (VK_EXT_conditional_rendering semantics).
 * A null address means there is no predicate.
 *
 * Every kernel that patches a job takes a predicate, so that a predicated
 * indirect draw or dispatch needs no second patcher. */
static inline bool
panlib_jm_predicate_pass(uint64_t pred_addr, uint32_t pred_inverted)
{
   if (pred_addr == 0)
      return true;

   const uint32_t value = *(global uint32_t *)pred_addr;

   return (value != 0) != (pred_inverted != 0);
}

/* Give a job its final type: the type it was meant to have if it is enabled,
 * Null if it should be skipped. Null jobs keep their place in the chain and
 * their dependencies, they just complete right away.
 *
 * A patcher must always call this, even to enable a job that the CPU queued
 * with the right type already: a batch can be submitted more than once, and
 * the previous run may have left a Null job behind. For the same reason the
 * type is rewritten, never OR-ed in. */
static inline void
panlib_jm_job_set_enabled(global uint8_t *job, enum mali_job_type type,
                          bool enabled)
{
   global struct mali_job_header_packed *header =
      (global struct mali_job_header_packed *)job;

   pan_unpack(header, JOB_HEADER, unpacked_header);
   pan_pack(header, JOB_HEADER, cfg) {
      memcpy(&cfg, &unpacked_header, sizeof(cfg));
      cfg.type = enabled ? type : MALI_JOB_TYPE_NULL;
   }
}

#endif /* PAN_ARCH <= 9 */

#if PAN_ARCH == 9

/* Fill what an indirect draw leaves to the GPU in a MALLOC_VERTEX job: the
 * job type, the vertex/index count and base vertex (PRIMITIVE section), the
 * instance count (INSTANCE_COUNT section) and, for indexed draws, the address
 * of the first index (INDICES section). Everything else was emitted by the
 * CPU. Pass a null indices address for non-indexed draws.
 *
 * Unlike Bifrost, the varying memory is allocated by the tiler, so there's no
 * need to know the vertex range and nothing else to patch in the job.
 *
 * Returns false if the job was turned into a Null job because there's nothing
 * to draw. */
static inline bool
panlib_patch_malloc_vertex_job(global uint8_t *job, uint32_t index_count,
                               uint32_t instance_count, int32_t vertex_offset,
                               uint64_t indices)
{
   const bool is_no_op = index_count == 0 || instance_count == 0;

   panlib_jm_job_set_enabled(job, MALI_JOB_TYPE_MALLOC_VERTEX, !is_no_op);

   if (is_no_op)
      return false;

   global struct mali_primitive_packed *prim =
      (global struct mali_primitive_packed *)(job + pan_section_offset(
                                                       MALLOC_VERTEX_JOB,
                                                       PRIMITIVE));
   pan_unpack(prim, PRIMITIVE, unpacked_prim);
   pan_pack(prim, PRIMITIVE, cfg) {
      memcpy(&cfg, &unpacked_prim, sizeof(cfg));
      cfg.index_count = index_count;
      cfg.base_vertex_offset = vertex_offset;
   }

   global struct mali_count_packed *count =
      (global struct mali_count_packed *)(job + pan_section_offset(
                                                   MALLOC_VERTEX_JOB,
                                                   INSTANCE_COUNT));
   pan_pack(count, COUNT, cfg) {
      cfg.count = instance_count;
   }

   if (indices) {
      global struct mali_indices_packed *ib =
         (global struct mali_indices_packed *)(job + pan_section_offset(
                                                        MALLOC_VERTEX_JOB,
                                                        INDICES));
      pan_pack(ib, INDICES, cfg) {
         cfg.address = indices;
      }
   }

   return true;
}

#endif /* PAN_ARCH == 9 */
