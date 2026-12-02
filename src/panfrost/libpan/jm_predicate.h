/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdint.h>
#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"

#if PAN_ARCH == 9
/* A job that only runs if a predicate passes, for panlib_jm_predicate_jobs
 * (jm_predicate.cl). */
struct panlib_jm_predicated_job {
   /* Address of the job descriptor. */
   uint64_t job;

   /* The enum mali_job_type the job has when it runs. */
   uint32_t type;
   uint32_t pad;
};

/* The table panlib_jm_predicate_jobs walks: this header, followed by
 * job_count entries of type struct panlib_jm_predicated_job.
 *
 * The CPU owns the table. It can keep adding jobs to it after the kernel was
 * queued, as long as the jobs are queued behind the kernel: the kernel reads
 * the table when it runs. */
struct panlib_jm_predicate_table {
   uint32_t job_count;
   uint32_t pad;
};
#endif
