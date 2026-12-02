/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"
#include "jm_patch.h"
#include "jm_predicate.h"

#if PAN_ARCH == 9
/* Predicate jobs that nothing else patches: the Job Manager has no
 * conditional execution, so a job that must only run if a value in memory
 * says so (VK_EXT_conditional_rendering) gets its type from a job that reads
 * the value first. A kernel that patches a job for another reason takes the
 * predicate itself (see panlib_jm_predicate_pass()), this one is for the
 * jobs the CPU emits complete: direct draws and dispatches.
 *
 * One invocation gives all the jobs of the table their type if the predicate
 * passes, and turns them into Null jobs if it doesn't. Dispatch with
 * panlib_1d(1).
 *
 * The CPU side of the contract is rules 4 and 6 of
 * src/panfrost/vulkan/jm/panvk_cmd_jobs.h: this kernel is queued with
 * Suppress Prefetch, the jobs of the table come right after it, depend on
 * it and have Suppress Prefetch too. Every job is written each time the
 * kernel runs, so it can run again when the batch is submitted again. */
KERNEL(1)
panlib_jm_predicate_jobs(global struct panlib_jm_predicate_table *table,
                         uint64_t pred_addr, uint32_t pred_inverted)
{
   const bool pass = panlib_jm_predicate_pass(pred_addr, pred_inverted);
   const uint32_t job_count = table->job_count;
   global struct panlib_jm_predicated_job *jobs =
      (global struct panlib_jm_predicated_job *)(table + 1);

   for (uint32_t i = 0; i < job_count; i++) {
      panlib_jm_job_set_enabled((global uint8_t *)jobs[i].job,
                                (enum mali_job_type)jobs[i].type, pass);
   }
}
#endif
