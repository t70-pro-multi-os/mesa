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
#include "draw_helper.h"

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

/* Write the number of workgroups of a COMPUTE job (PAYLOAD section). The rest
 * of the payload (workgroup size, task split, shader environment) was emitted
 * by the CPU and is kept. The task increment is clamped by the hardware to
 * the size of the job along the task axis, so it doesn't need to follow. */
static inline void
panlib_jm_set_workgroup_count(global uint8_t *job, uint32_t wg_count_x,
                              uint32_t wg_count_y, uint32_t wg_count_z)
{
   global struct mali_compute_payload_packed *payload =
      (global struct mali_compute_payload_packed *)(job + pan_section_offset(
                                                             COMPUTE_JOB,
                                                             PAYLOAD));

   pan_unpack(payload, COMPUTE_PAYLOAD, unpacked_payload);
   pan_pack(payload, COMPUTE_PAYLOAD, cfg) {
      memcpy(&cfg, &unpacked_payload, sizeof(cfg));
      cfg.workgroup_count_x = wg_count_x;
      cfg.workgroup_count_y = wg_count_y;
      cfg.workgroup_count_z = wg_count_z;
   }
}

/* Fill what the CPU leaves to the GPU in a COMPUTE job whose size is only
 * known at execution time (panvk_jm_compute_job_info::gpu_wg_count in PanVK):
 * the job type and the number of workgroups. A job with nothing to run is
 * turned into a Null job, and false is returned. */
static inline bool
panlib_jm_patch_compute_job(global uint8_t *job, uint32_t wg_count_x,
                            uint32_t wg_count_y, uint32_t wg_count_z)
{
   const bool is_no_op = wg_count_x == 0 || wg_count_y == 0 || wg_count_z == 0;

   panlib_jm_job_set_enabled(job, MALI_JOB_TYPE_COMPUTE, !is_no_op);

   if (is_no_op)
      return false;

   panlib_jm_set_workgroup_count(job, wg_count_x, wg_count_y, wg_count_z);
   return true;
}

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

/* How many draws of an indirect draw call are to be drawn: max_draw_count,
 * limited by the 32-bit count at count_addr if there is a count buffer
 * (vkCmdDraw*IndirectCount). A null address means there is none. */
static inline uint32_t
panlib_jm_draw_count(uint64_t count_addr, uint32_t max_draw_count)
{
   if (count_addr == 0)
      return max_draw_count;

   return min(*(global uint32_t *)count_addr, max_draw_count);
}

/* Write a 32-bit draw parameter where the shader reads it: offset bytes into
 * a block of FAUs (the push uniforms of one job). Nothing is written if the
 * shader doesn't use the parameter (offset is PANLIB_JM_NO_SYSVAL). */
static inline void
panlib_jm_write_sysval(global uint8_t *faus, uint32_t offset, uint32_t value)
{
   if (offset != PANLIB_JM_NO_SYSVAL)
      *(global uint32_t *)(faus + offset) = value;
}

/* Fold the base instance in the offsets of per-instance attributes. The job
 * instance offset is kept at zero (instance_id has to be zero-based for
 * divisors to work), so this is how an attribute gets to start at
 * firstInstance.
 *
 * attribs points to the attribute descriptors of the draw (the start of the
 * VS driver set), infos to a table indexed by attribute location, mask says
 * which attributes are per-instance.
 *
 * The offset is written, not added to what is there: a batch can be submitted
 * again, and several draws may share the descriptors as long as they agree on
 * the base instance. */
static inline void
panlib_jm_patch_instance_attribs(
   global uint32_t *attribs, constant struct panlib_jm_instance_attrib *infos,
   uint32_t mask, uint32_t first_instance)
{
   for (uint32_t i = 0; i < 32; i++) {
      if (!(mask & (1u << i)))
         continue;

      /* The offset is the third word of the attribute descriptor. */
      global uint32_t *offset =
         &attribs[(i * pan_size(ATTRIBUTE) / sizeof(uint32_t)) + 2];

      *offset = infos[i].offset + first_instance * infos[i].stride;
   }
}

#endif /* PAN_ARCH == 9 */
