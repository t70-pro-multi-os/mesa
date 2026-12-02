/*
 * Copyright © 2026 Igalia S.L.
 * Copyright © 2026 lexia lim
 *
 * The entry points are derived from csf/panvk_vX_cmd_cond_render.c.
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * VK_EXT_conditional_rendering for Valhall GPUs with a Job Manager frontend
 * (v9).
 *
 * The CSF backend wraps a draw in a branch of the command stream. A job
 * chain has no branch: a job that must not run is turned into a Null job
 * before the job manager starts it, by an earlier job of the chain that
 * reads the predicate. How every kind of job gets there is rule 6 of
 * jm/panvk_cmd_jobs.h. This file holds the state, and the table of
 * predicated jobs behind panvk_jm_add_predicated_job().
 *
 * Secondary command buffers are recorded as a list of commands that is played
 * back into the primary one, so they inherit its predicate without anything
 * being done for it.
 */

#include "genxml/gen_macros.h"

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_jobs.h"
#include "panvk_cmd_precomp.h"
#include "panvk_entrypoints.h"

#include "jm_predicate.h"

#if PAN_ARCH != 9
#error "This file is only meant for Valhall GPUs with a JM frontend"
#endif

/* How many jobs the table of a patcher takes. A table is allocated for that
 * many jobs whatever it ends up holding, so a run of predicated jobs starts
 * with a small table, which holds a draw with a few views, and only a run
 * that fills a table goes on with big ones: a patcher every 64 jobs of a long
 * run of predicated draws is little. */
#define PANVK_JM_PREDICATE_TABLE_JOBS_FIRST 8
#define PANVK_JM_PREDICATE_TABLE_JOBS_MAX 64

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBeginConditionalRendering2EXT)(
   VkCommandBuffer commandBuffer,
   const VkConditionalRenderingBeginInfo2EXT *pConditionalRenderingBegin)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   assert(!cmdbuf->state.cond_render.enabled);
   cmdbuf->state.cond_render.enabled = true;
   cmdbuf->state.cond_render.addr =
      pConditionalRenderingBegin->addressRange.address;
   cmdbuf->state.cond_render.inverted =
      pConditionalRenderingBegin->flags &
      VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT;
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdEndConditionalRenderingEXT)(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   assert(cmdbuf->state.cond_render.enabled);
   cmdbuf->state.cond_render.enabled = false;
}

/* Whether a job that is predicated on pred would continue the run of jobs of
 * the table of the batch: same predicate, and nothing else queued since the
 * last job of the table. The jobs of a table must form one run behind the
 * patcher (rule 4b of jm/panvk_cmd_jobs.h). */
static bool
predicate_run_continues(const struct panvk_batch *batch,
                        const struct panvk_jm_predicate *pred)
{
   return batch->cond_render.patcher != 0 &&
          batch->cond_render.pred_addr == pred->addr &&
          batch->cond_render.pred_inverted == pred->inverted &&
          batch->cond_render.last_job == panvk_jm_last_job(batch);
}

/* Whether the table of the batch takes a job that is predicated on pred and
 * whose dependency in slot 1 is dep1. The job gives that slot up for the
 * patcher, so the dependency must be one the patcher waits for: nothing, the
 * dependency of the patcher, or a job of the table. */
static bool
predicate_table_takes(const struct panvk_batch *batch,
                      const struct panvk_jm_predicate *pred, unsigned dep1)
{
   return predicate_run_continues(batch, pred) &&
          batch->cond_render.job_count < batch->cond_render.capacity &&
          (dep1 == 0 || dep1 == batch->cond_render.dep ||
           dep1 >= batch->cond_render.patcher);
}

/* Start a new table of capacity jobs in the current batch: allocate it, and
 * queue the patcher that walks it when it runs, waiting for job dep. */
static VkResult
predicate_table_open(struct panvk_cmd_buffer *cmdbuf,
                     const struct panvk_jm_predicate *pred, unsigned dep,
                     uint32_t capacity)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   const size_t size =
      sizeof(struct panlib_jm_predicate_table) +
      ((size_t)capacity * sizeof(struct panlib_jm_predicated_job));
   struct pan_ptr table =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, size, sizeof(uint64_t));

   if (!table.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   *(struct panlib_jm_predicate_table *)table.cpu =
      (struct panlib_jm_predicate_table){0};

   /* The patcher must be done with the jobs before the job manager fetches
    * them, hence PANVK_JM_PATCHER_BARRIER. It is not a job barrier: like the
    * other patchers of rule 6, it reads the predicate without waiting for
    * the jobs queued before it, and waits only for dep, the dependency the
    * first job of the table gives up for it. */
   struct panvk_precomp_ctx precomp_ctx = panvk_per_arch(precomp_cs)(cmdbuf);

   panlib_jm_predicate_jobs(&precomp_ctx, panlib_1d_with_jm_deps(1, dep, 0),
                            PANVK_JM_PATCHER_BARRIER, table.gpu, pred->addr,
                            pred->inverted);

   batch->cond_render.patcher = panvk_jm_last_job(batch);
   batch->cond_render.dep = dep;
   batch->cond_render.last_job = batch->cond_render.patcher;
   batch->cond_render.pred_addr = pred->addr;
   batch->cond_render.pred_inverted = pred->inverted;
   batch->cond_render.table = table.cpu;
   batch->cond_render.capacity = capacity;
   batch->cond_render.job_count = 0;
   return VK_SUCCESS;
}

unsigned
panvk_per_arch(jm_cond_render_add_job)(struct panvk_cmd_buffer *cmdbuf,
                                       enum mali_job_type type, unsigned flags,
                                       unsigned dep1, unsigned dep2,
                                       const struct pan_ptr *job)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;
   const struct panvk_jm_predicate pred = panvk_jm_cmd_predicate(cmdbuf);

   assert(batch && pred.addr);

   if (!predicate_table_takes(batch, &pred, dep1)) {
      /* A run of jobs that filled its table goes on in a big one. */
      const bool long_run =
         predicate_run_continues(batch, &pred) &&
         batch->cond_render.job_count == batch->cond_render.capacity;
      const uint32_t capacity = long_run ? PANVK_JM_PREDICATE_TABLE_JOBS_MAX
                                         : PANVK_JM_PREDICATE_TABLE_JOBS_FIRST;

      if (predicate_table_open(cmdbuf, &pred, dep1, capacity) != VK_SUCCESS) {
         /* The error is recorded, the command buffer can't be submitted.
          * Keep the chain consistent for what is recorded after this. */
         return panvk_jm_add_job(batch, type, flags, dep1, dep2, job);
      }
   }

   const unsigned patcher = batch->cond_render.patcher;

   /* Every job from the patcher to this one has Suppress Prefetch: the
    * patcher, and the jobs of the table, which are all there is behind
    * it. */
   assert(batch->no_prefetch_from != 0 && batch->no_prefetch_from <= patcher);

   /* The job must not start before the patcher is done. A dependency that
    * was queued after the patcher is a job of the table, which waits for the
    * patcher. One from before is the dependency of the patcher
    * (predicate_table_takes()), and gives up its slot. */
   if (dep1 <= patcher)
      dep1 = patcher;

   /* The table may take another job after this one. */
   const unsigned index = panvk_jm_add_job(
      batch, type, flags | PANVK_JM_JOB_SUPPRESS_PREFETCH, dep1, dep2, job);

   struct panlib_jm_predicate_table *table = batch->cond_render.table;
   struct panlib_jm_predicated_job *jobs = (void *)(table + 1);

   jobs[batch->cond_render.job_count++] = (struct panlib_jm_predicated_job){
      .job = job->gpu,
      .type = type,
   };
   table->job_count = batch->cond_render.job_count;
   batch->cond_render.last_job = index;

   return index;
}
