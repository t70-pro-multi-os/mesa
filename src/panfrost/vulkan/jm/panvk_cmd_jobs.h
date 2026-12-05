/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_JOBS_H
#define PANVK_CMD_JOBS_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_instance.h"

#include "pan_jc.h"

#if PAN_ARCH >= 9
#include "draw_helper.h"
#endif

#include "util/u_dynarray.h"

/*
 * Queueing jobs on the vertex/tiler/compute chain of a batch
 * ==========================================================
 *
 * This is the one place that knows how jobs get on batch->vtc_jc on the Job
 * Manager architectures (v6, v7, v9). The job header has the same layout on
 * all of them:
 *
 *    word 0-3  exception status, first incomplete task, fault pointer.
 *              Written by the GPU, zeroed by the queue when a batch is
 *              submitted again (hence batch->jobs).
 *    word 4    type (bits 1-7), barrier (bit 8), suppress prefetch (bit 11),
 *              index (bits 16-31)
 *    word 5    dependency 1 (bits 0-15), dependency 2 (bits 16-31): indices
 *              of jobs that must have completed before this one starts,
 *              0 for none
 *    word 6-7  next job in the chain
 *
 * Rules:
 *
 * 1. Job indices are 16 bits wide and zero means "no dependency", so a chain
 *    can't hold more than PANVK_JM_MAX_JOB_INDEX jobs. A job can only depend
 *    on jobs of its own chain. Before queueing a group of jobs that depend
 *    on each other, call panvk_jm_reserve_jobs() with the size of the group:
 *    it starts a new batch if the group doesn't fit. Splitting a batch
 *    throws away everything that is tied to it (framebuffer descriptor, TLS,
 *    tiler contexts), so reserve first and allocate those after.
 *    Precompiled kernels (panvk_per_arch(dispatch_precomp)) don't reserve
 *    anything themselves, count them in.
 *
 * 2. Every job goes through panvk_jm_add_job(), which links it in the chain
 *    and records it in batch->jobs. Don't call pan_jc_add_job() and
 *    util_dynarray_append() by hand. Two things still do: the fragment jobs,
 *    which live on their own chain (batch->frag_jc), and the Bifrost draw
 *    path (panvk_vX_cmd_draw.c).
 *
 * 3. Jobs that feed the tiler (MALLOC_VERTEX on v9, TILER and INDEXED_VERTEX
 *    on Bifrost) must run in the order they were queued: pan_jc_add_job()
 *    writes the index of the previous tiler job in dependency slot 2,
 *    overwriting whatever the caller passed there (the first tiler job of a
 *    chain is the only exception). Only dependency slot 1 is available to
 *    such jobs, and panvk_jm_add_job() asserts that slot 2 is left alone.
 *
 * 4. GPU-patched jobs. Some jobs are completed on the GPU by an earlier job
 *    of the same chain, the patcher: indirect draws and dispatches (counts,
 *    addresses, the job type) and anything that is predicated (the type is
 *    rewritten to Null). The job manager may read a job descriptor before
 *    the jobs it depends on have completed (prefetch), and would then run
 *    the job as the CPU left it. So:
 *
 *    a. The patcher has Suppress Prefetch set (PANVK_JM_PATCHER_BARRIER for
 *       a precompiled kernel, PANVK_JM_JOB_SUPPRESS_PREFETCH otherwise).
 *
 *    b. The patched job is queued right after its patcher. If something has
 *       to sit in between, or if one patcher patches several jobs, every job
 *       from the patcher up to the one before the last patched job must have
 *       Suppress Prefetch set too. panvk_jm_add_patched_job() asserts this.
 *
 *    c. The patched job depends on its patcher, through dependency slot 1 if
 *       it feeds the tiler (rule 3). panvk_jm_add_patched_job() takes care
 *       of it.
 *
 *    d. The patcher writes the final job type every time it runs, with
 *       panlib_jm_job_set_enabled() (libpan/jm_patch.h). A batch can be
 *       submitted several times and only words 0-3 are reset in between, so
 *       the type left by the previous run can't be trusted, and OR-ing a
 *       type in is wrong.
 *
 *    e. Things that only shaders read (FAUs, attribute and buffer
 *       descriptors) are fetched when the job runs. Patching those only
 *       needs the dependency.
 *
 *    Why rule b asks for the bit on the whole run: in every upstream user
 *    the job queued right before a patched job has the bit. That is the
 *    patcher itself for gallium indirect dispatches on v9 and for the
 *    Bifrost indirect draws, and the descriptor copy job that Bifrost
 *    indirect dispatches put between the two, in which case the patcher
 *    doesn't have the bit at all (panvk_vX_cmd_dispatch.c). This reads as
 *    "job N has the bit: job N+1 isn't fetched before N is done", with the
 *    job manager looking one job ahead. Nothing says that it never looks
 *    further, so every job of the run carries the bit. Rule e is an
 *    assumption as well: that prefetch stops at the job descriptor.
 *
 * 5. Arrays of GPU-patched jobs. A patcher that is dispatched with one
 *    invocation per element (the indirect draw helper, one invocation per
 *    draw) takes its jobs as an array: same type, a constant stride, queued
 *    in array order right after the patcher. Allocate the array in one go
 *    (panvk_cmd_alloc_desc_array()), fill the jobs, dispatch the patcher,
 *    then queue the whole array with panvk_jm_add_patched_job_array(), which
 *    applies rule 4. The reservation (rule 1) is the array plus the
 *    patcher. Keep arrays reasonably small, see
 *    panvk_jm_draws_per_helper().
 *
 * 6. Predicated jobs (v9). While conditional rendering is enabled
 *    (VK_EXT_conditional_rendering), the draws and dispatches of the
 *    application only run if a 32-bit value in one of its buffers says so,
 *    and that value is only known when the GPU gets there: an earlier job
 *    may write it. The job manager can't skip a job on a condition, so
 *    another job has to turn it into a Null job before it starts, which
 *    makes every such job a GPU-patched job (rule 4). There are two kinds:
 *
 *    a. The job has a patcher anyway: an indirect draw or dispatch, a job
 *       sized by the setup stage of a poly chain. The patcher is given
 *       panvk_jm_cmd_predicate() and leaves a Null job if it fails.
 *
 *    b. The CPU emits the job complete: a direct draw or dispatch, the
 *       compute jobs of a direct poly chain. Queue it with
 *       panvk_jm_add_predicated_job() where panvk_jm_add_job() would be
 *       used. With a predicate, the job is recorded in a table, and one
 *       patcher queued ahead of the jobs of the table (the kernel
 *       panlib_jm_predicate_jobs, libpan/jm_predicate.cl) gives each of them
 *       its type or Null. Consecutive predicated jobs share a table, hence
 *       a patcher: the CPU keeps filling the table after the patcher is
 *       queued. All those jobs have Suppress Prefetch (rule 4b), and a
 *       table is closed as soon as anything else gets queued behind it.
 *
 *    A patcher reads the predicate when it runs, which can be before the jobs
 *    queued ahead of it are done. That is enough: a write only has to be
 *    visible to conditional rendering after a pipeline barrier, an event or
 *    another submission. Events and submissions end the batch, and a
 *    pipeline barrier either ends it or queues a job that every later job,
 *    the patcher included, waits for (rule 7), so the patcher never reads
 *    the predicate before a write that a barrier orders. Two patchers of
 *    one conditional rendering block can read different values if the
 *    buffer is written between their batches, which the extension allows.
 *
 *    The jobs of a table give dependency slot 1 up for the patcher (slot 2
 *    stays theirs). The patcher waits for the job the first of them had
 *    there, and a job whose slot 1 holds another job queued before the
 *    patcher starts a new table.
 *
 *    The patchers of kind b take job indices (rule 1): count
 *    panvk_jm_predicate_patcher_count() in.
 *
 * 7. Pipeline barriers outside render passes (v9). The batch that is open
 *    then only holds compute and write-value jobs (render passes close their
 *    batch when they end), and a barrier doesn't end it: it queues one job
 *    with the job barrier bit, which waits for every job queued before it.
 *    If the barrier makes writes available (a source access mask with a
 *    write, a layout transition, a queue family transfer), that job is a
 *    CACHE_FLUSH job that cleans and invalidates the shader core, job
 *    manager and L2 caches, which is what the kernel does between two job
 *    chains; otherwise it is a Null job. Its index is batch->barrier_job.
 *
 *    The barrier bit is not known to hold back more than the job that has
 *    it, so panvk_jm_add_job() makes every job queued after the barrier job
 *    wait for it: a job that depends on nothing queued since gets it as a
 *    dependency, in slot 1 if that is free, in slot 2 if the job doesn't
 *    feed the tiler, and the barrier bit otherwise. A job that waits for a
 *    job queued after the barrier job waits for it through that one. This
 *    covers every job of the chain because they all go through
 *    panvk_jm_add_job() (rule 2): the Bifrost draw path is the exception,
 *    and it only queues jobs in render passes, which start a batch of their
 *    own.
 *
 *    A barrier still ends the batch when that batch can't take the job
 *    (rule 1), when it has writes deferred to its end, when it leaves the
 *    ZERO_INITIALIZED layout (the decode runs in a batch of its own), in a
 *    render pass, and with the jm_barrier_split debug switch.
 *
 * Debug switches
 * --------------
 *
 * Rule 4 rests on assumptions about the job manager (see above). PANVK_DEBUG
 * flags replace them with something stronger, at a cost, to tell an ordering
 * problem from anything else:
 *
 *    jm_no_prefetch  Every job of the chain has Suppress Prefetch set, the
 *                    flush jobs of jm_flush included.
 *
 *    jm_flush        A CACHE_FLUSH job sits in front of each job that the
 *                    caller makes wait for other jobs (a dependency or a
 *                    barrier), and the job waits for the flush instead. The
 *                    flush cleans and invalidates the shader core, job
 *                    manager and L2 caches, and the tiler caches as well
 *                    when the job feeds the tiler. Consecutive jobs that
 *                    wait for the same jobs share one flush, and the first
 *                    job of a chain has nothing to flush. This assumes that
 *                    what the GPU writes may otherwise stay in a cache that
 *                    the job manager, the tiler or the shader cores of the
 *                    next job don't look in.
 *
 *                    A flush in front of a job that feeds the tiler also
 *                    waits for the previous tiler job, which that job waits
 *                    for anyway (rule 3), so no tiler job of the chain runs
 *                    while the tiler caches are flushed. The wait that rule
 *                    3 adds between two tiler jobs brings no flush of its
 *                    own: it keeps the work of the tiler in order, and the
 *                    tiler is assumed to see what it wrote itself. Other
 *                    jobs may run while a flush does, and this assumes that
 *                    cleaning and invalidating a cache is safe then: dirty
 *                    lines are written back before they are dropped, and a
 *                    running job fetches what it needs again.
 *
 *    jm_split        The patcher of an indirect dispatch, and on v9 the
 *                    helper of an array of indirect draws of the
 *                    application, ends its batch, and the jobs it patches
 *                    start the next one. Batches run one after the other and
 *                    the kernel flushes the caches at the end of each chain,
 *                    so neither prefetch nor caches within a chain matter to
 *                    those jobs. Inside a render pass this costs a write and
 *                    a read back of the framebuffer per draw. Draws
 *                    generated for geometry shaders keep their chain: it has
 *                    more than one patcher, and the draw reads what the jobs
 *                    in front of it left in the poly heap. So do the draws
 *                    whose caller queues jobs of its own around them
 *                    (panvk_jm_draw::extra_jobs), and the indirect draws of
 *                    the Bifrost draw path.
 *
 *    jm_barrier_split
 *                    Every pipeline barrier ends the batch, as rule 7 does
 *                    in the cases it lists: the jobs after the barrier start
 *                    a new chain, which only starts once the previous one is
 *                    done and its writes are flushed by the kernel.
 *
 * panvk_jm_add_job() applies the first two, so they cover everything that
 * goes through it (rule 2). With jm_flush, a group of jobs takes up to
 * panvk_jm_job_slots() of its size in job indices, and job index
 * reservations (rule 1) count that many.
 */

/* Job index 0 means "no dependency", and UINT16_MAX is left unused, as
 * by the batch split of the Bifrost draw path (panvk_vX_cmd_draw.c). */
#define PANVK_JM_MAX_JOB_INDEX (UINT16_MAX - 1)

enum panvk_jm_job_flags {
   /* Wait for all the jobs queued before this one. */
   PANVK_JM_JOB_BARRIER = 1 << 0,

   /* Don't let the job manager fetch what follows before this job is done,
    * see rule 4. */
   PANVK_JM_JOB_SUPPRESS_PREFETCH = 1 << 1,
};

/* Barrier to pass to a precompiled kernel that patches the job(s) queued
 * after it (rule 4a). */
#define PANVK_JM_PATCHER_BARRIER PANLIB_BARRIER_JM_SUPPRESS_PREFETCH

/* How many job indices a group of job_count jobs takes at most. With
 * jm_flush each job may bring a cache flush job along, see the debug
 * switches above. Bounds on what a group of jobs queues go through this. */
static inline unsigned
panvk_jm_job_slots(unsigned job_count)
{
   return PANVK_DEBUG(JM_FLUSH) ? job_count * 2 : job_count;
}

/* The largest group of jobs a chain can take. */
static inline unsigned
panvk_jm_max_job_group(void)
{
   return PANVK_JM_MAX_JOB_INDEX / panvk_jm_job_slots(1);
}

/* Make sure the current batch can take job_count more jobs, starting a new
 * batch if it can't (or if there is none). Returns the batch to use: don't
 * keep a batch pointer across this call. */
static inline struct panvk_batch *
panvk_jm_reserve_jobs(struct panvk_cmd_buffer *cmdbuf, unsigned job_count)
{
   struct panvk_batch *batch = cmdbuf->cur_batch;

   assert(job_count <= panvk_jm_max_job_group());
   job_count = panvk_jm_job_slots(job_count);

   if (batch && batch->vtc_jc.job_index + job_count >= UINT16_MAX) {
      panvk_per_arch(cmd_close_batch)(cmdbuf);
      batch = NULL;
   }

   if (!batch)
      batch = panvk_per_arch(cmd_open_batch)(cmdbuf);

   return batch;
}

/* Index of the last job queued on the chain, zero if the chain is empty. This
 * is how to get the index of a job that was queued by something that doesn't
 * return it, a precompiled kernel for instance. */
static inline unsigned
panvk_jm_last_job(const struct panvk_batch *batch)
{
   return batch->vtc_jc.job_index;
}

static inline unsigned
jm_queue_job(struct panvk_batch *batch, enum mali_job_type type,
             unsigned flags, unsigned dep1, unsigned dep2,
             const struct pan_ptr *job)
{
   const bool suppress_prefetch = flags & PANVK_JM_JOB_SUPPRESS_PREFETCH;

   /* Rule 1 */
   assert(batch->vtc_jc.job_index < PANVK_JM_MAX_JOB_INDEX);
   assert(dep1 <= batch->vtc_jc.job_index && dep2 <= batch->vtc_jc.job_index);

   unsigned index =
      pan_jc_add_job(&batch->vtc_jc, type, flags & PANVK_JM_JOB_BARRIER,
                     suppress_prefetch, dep1, dep2, job, false);

   /* Rule 2 */
   util_dynarray_append(&batch->jobs, job->cpu);

   /* Rule 4b bookkeeping */
   if (!suppress_prefetch)
      batch->no_prefetch_from = 0;
   else if (!batch->no_prefetch_from)
      batch->no_prefetch_from = index;

   return index;
}

/* The jm_flush debug switch: queue the cache flush job that a job of the
 * given type, which waits for dep1 and dep2 (or for everything before it,
 * with barrier), then waits for. Returns its index, zero if there is none.
 *
 * In front of a job that feeds the tiler, the flush takes the previous tiler
 * job as its second dependency: dependency slot 2 is free on the flush, and
 * the job waits for that tiler job anyway (rule 3), so nothing runs later
 * than it would without the flush.
 *
 * The flush takes over Suppress Prefetch from the job queued before it:
 * when that one is a patcher, the flush sits between it and a patched job
 * (rule 4b). With jm_no_prefetch it has the bit like every other job. */
static inline unsigned
jm_debug_flush_job(struct panvk_batch *batch, enum mali_job_type type,
                   bool barrier, unsigned dep1, unsigned dep2)
{
   const bool tiler = job_uses_tiling(type);

   if (tiler) {
      assert(dep2 == 0);
      dep2 = batch->vtc_jc.tiler_dep;
   }

   if (!barrier && batch->debug_flush.job &&
       batch->debug_flush.tiler == tiler && batch->debug_flush.dep1 == dep1 &&
       batch->debug_flush.dep2 == dep2)
      return batch->debug_flush.job;

   struct pan_ptr job = panvk_cmd_alloc_desc(batch->cmdbuf, CACHE_FLUSH_JOB);
   if (!job.gpu)
      return 0;

   pan_section_pack(job.cpu, CACHE_FLUSH_JOB, PAYLOAD, cfg) {
      cfg.clean_shader_core_ls = true;
      cfg.invalidate_shader_core_ls = true;
      cfg.invalidate_shader_core_other = true;
      cfg.job_manager_clean = true;
      cfg.job_manager_invalidate = true;
      cfg.tiler_clean = tiler;
      cfg.tiler_invalidate = tiler;
      cfg.l2_clean = true;
      cfg.l2_invalidate = true;
   }

   unsigned flags = barrier ? PANVK_JM_JOB_BARRIER : 0;
   if (batch->no_prefetch_from || PANVK_DEBUG(JM_NO_PREFETCH))
      flags |= PANVK_JM_JOB_SUPPRESS_PREFETCH;

   unsigned index = jm_queue_job(batch, MALI_JOB_TYPE_CACHE_FLUSH, flags,
                                 dep1, dep2, &job);

   /* A flush that comes after a barrier only covers what was queued before
    * it: don't hand it to the next job. */
   batch->debug_flush.dep1 = dep1;
   batch->debug_flush.dep2 = dep2;
   batch->debug_flush.tiler = tiler;
   batch->debug_flush.job = barrier ? 0 : index;
   return index;
}

/* Queue a job on the vertex/tiler/compute chain. dep1 and dep2 are the
 * indices of the jobs this one depends on, or zero. Returns the index of the
 * job. */
static inline unsigned
panvk_jm_add_job(struct panvk_batch *batch, enum mali_job_type type,
                 unsigned flags, unsigned dep1, unsigned dep2,
                 const struct pan_ptr *job)
{
   /* Rule 3 */
   assert(!job_uses_tiling(type) || dep2 == 0);

   /* Rule 7 */
   const unsigned barrier_job = batch->barrier_job;

   if (barrier_job && !(flags & PANVK_JM_JOB_BARRIER) && dep1 < barrier_job &&
       dep2 < barrier_job) {
      if (!dep1)
         dep1 = barrier_job;
      else if (!dep2 && !job_uses_tiling(type))
         dep2 = barrier_job;
      else
         flags |= PANVK_JM_JOB_BARRIER;
   }

   if (PANVK_DEBUG(JM_NO_PREFETCH))
      flags |= PANVK_JM_JOB_SUPPRESS_PREFETCH;

   /* Nothing comes before the first job of the chain: a barrier on it waits
    * for nothing. */
   if (PANVK_DEBUG(JM_FLUSH) && batch->vtc_jc.job_index &&
       (dep1 || dep2 || (flags & PANVK_JM_JOB_BARRIER))) {
      unsigned flush = jm_debug_flush_job(
         batch, type, flags & PANVK_JM_JOB_BARRIER, dep1, dep2);

      if (flush) {
         dep1 = flush;
         dep2 = 0;
      }
   }

   return jm_queue_job(batch, type, flags, dep1, dep2, job);
}

/* Queue a WRITE_VALUE job: the job manager itself stores something at addr,
 * no shader involved. The descriptor is a job header and a payload made of
 * the address, the type and an immediate:
 *
 *    MALI_WRITE_VALUE_TYPE_IMMEDIATE_{8,16,32,64}  the low bits of value
 *    MALI_WRITE_VALUE_TYPE_ZERO                    a zero (unused here)
 *    MALI_WRITE_VALUE_TYPE_SYSTEM_TIMESTAMP        64 bits, the timestamp
 *    MALI_WRITE_VALUE_TYPE_CYCLE_COUNTER           64 bits, the GPU cycle
 *                                                  counter
 *
 * The last two only tick while the kernel keeps the counters enabled, which
 * it does for a job chain when asked to (panvk_batch::needs_cycle_count,
 * set here) and if it is recent enough to know about it: check
 * pan_kmod_dev_props::gpu_can_query_timestamp before asking for them.
 *
 * There is no "add" type: something that accumulates on the GPU needs a
 * shader, see panvk_per_arch(jm_query_counter_add_gpu)().
 *
 * Returns the index of the job, zero if it could not be allocated (the
 * error is recorded on the command buffer). */
static inline unsigned
panvk_jm_add_write_value_job(struct panvk_cmd_buffer *cmdbuf,
                             struct panvk_batch *batch,
                             enum mali_write_value_type type, uint64_t addr,
                             uint64_t value, unsigned flags)
{
   struct pan_ptr job = panvk_cmd_alloc_desc(cmdbuf, WRITE_VALUE_JOB);

   if (!job.gpu)
      return 0;

   pan_section_pack(job.cpu, WRITE_VALUE_JOB, PAYLOAD, payload) {
      payload.type = type;
      payload.address = addr;
      payload.immediate_value = value;
   }

   if (type == MALI_WRITE_VALUE_TYPE_SYSTEM_TIMESTAMP ||
       type == MALI_WRITE_VALUE_TYPE_CYCLE_COUNTER)
      batch->needs_cycle_count = true;

   return panvk_jm_add_job(batch, MALI_JOB_TYPE_WRITE_VALUE, flags, 0, 0,
                           &job);
}

/* Queue a job that is patched on the GPU by the job whose index is patcher
 * (rule 4). The job is queued with the type the CPU wants it to have if the
 * patcher lets it run, so that the tiler chain is right. Tiler jobs must pass
 * zero for dep2 (rule 3). Set PANVK_JM_JOB_SUPPRESS_PREFETCH in flags if
 * another job patched by the same patcher follows. */
static inline unsigned
panvk_jm_add_patched_job(struct panvk_batch *batch, enum mali_job_type type,
                         unsigned flags, unsigned patcher, unsigned dep2,
                         const struct pan_ptr *job)
{
   /* Rule 4b: every job from the patcher to the last one queued has Suppress
    * Prefetch set. */
   assert(patcher != 0 && patcher <= batch->vtc_jc.job_index);
   assert(batch->no_prefetch_from != 0 && batch->no_prefetch_from <= patcher);

   return panvk_jm_add_job(batch, type, flags, patcher, dep2, job);
}

/* Queue an array of count jobs that are all patched by the job whose index
 * is patcher (rules 4 and 5). The jobs are stride bytes apart, in the order
 * they must run. Every job but the last gets Suppress Prefetch, so that the
 * job manager fetches none of them before the patcher is done. */
static inline void
panvk_jm_add_patched_job_array(struct panvk_batch *batch,
                               enum mali_job_type type, unsigned patcher,
                               const struct pan_ptr *jobs, uint32_t stride,
                               uint32_t count)
{
   for (uint32_t i = 0; i < count; i++) {
      const struct pan_ptr job = {
         .cpu = (uint8_t *)jobs->cpu + ((size_t)i * stride),
         .gpu = jobs->gpu + ((uint64_t)i * stride),
      };

      panvk_jm_add_patched_job(
         batch, type, i + 1 < count ? PANVK_JM_JOB_SUPPRESS_PREFETCH : 0,
         patcher, 0, &job);
   }
}

/* How many draws one indirect draw helper is given at most. Each draw costs
 * jobs_per_draw job descriptors, FAU blocks and maybe attribute descriptors
 * whether it ends up drawing something or not, and a draw call with a count
 * buffer can ask for many more draws than it uses, so don't make this
 * large. */
#define PANVK_JM_MAX_DRAWS_PER_HELPER 256

/* The number of draws to put in one array of GPU-patched draws when each
 * draw takes jobs_per_draw jobs (one per layer or view): what fits in an
 * empty job chain along with the helper, capped. */
static inline uint32_t
panvk_jm_draws_per_helper(uint32_t jobs_per_draw)
{
   assert(jobs_per_draw > 0 && jobs_per_draw < panvk_jm_max_job_group());

   return MIN2(PANVK_JM_MAX_DRAWS_PER_HELPER,
               (panvk_jm_max_job_group() - 1) / jobs_per_draw);
}

#if PAN_ARCH >= 9
/* Offset of a graphics sysval in the FAUs of a shader, for the GPU-side
 * helpers that write draw parameters (libpan/draw_helper.cl).
 * PANLIB_JM_NO_SYSVAL if the shader doesn't read it. */
#define shader_sysval_fau_offset(__shader, __name)                             \
   (shader_uses_sysval(__shader, graphics, __name)                             \
       ? (uint32_t)shader_remapped_sysval_offset(                              \
            __shader, sysval_offset(graphics, __name))                         \
       : PANLIB_JM_NO_SYSVAL)

/* What a Valhall COMPUTE job is made of, for panvk_jm_fill_compute_job(). */
struct panvk_jm_compute_job_info {
   /* Any shader compiled as a compute shader: the compute shader of a
    * dispatch, a precompiled kernel, or the compute variant of a graphics
    * stage (see jm/panvk_cmd_poly.h). */
   const struct panvk_shader_variant *shader;

   /* Number of workgroups along each axis. */
   struct pan_compute_dim wg_count;

   /* The workgroup counts are only known by the GPU: an earlier job of the
    * chain (the patcher, see rule 4 above) writes them in the job with
    * panlib_jm_patch_compute_job() (libpan/jm_patch.h). wg_count is ignored,
    * and the job must be queued with panvk_jm_add_patched_job(). */
   bool gpu_wg_count;

   /* Shader environment: resource table (zero if the shader has none),
    * local storage descriptor, FAUs and how many of them there are. */
   uint64_t res_table;
   uint64_t tsd;
   uint64_t fau;
   uint32_t fau_count;
};

/* Fill a Valhall COMPUTE job. The descriptor is two sections:
 *
 *    JOB_HEADER   type, dependencies, next job (written when the job is
 *                 queued)
 *    PAYLOAD      workgroup size, "allow merging workgroups", task split
 *                 (increment and axis), workgroup count x/y/z    <- patched
 *                 workgroup offset x/y/z (always zero here), and the shader
 *                 environment (resources, shader, thread storage, FAUs)
 *
 * This is the only place that packs the payload: dispatches, precompiled
 * kernels and the compute jobs of render batches all come here, so they agree
 * on the task split and on what a patcher may rewrite. job points to a
 * COMPUTE_JOB descriptor (panvk_cmd_alloc_desc(cmdbuf, COMPUTE_JOB)). */
static inline void
panvk_jm_fill_compute_job(struct panvk_physical_device *phys_dev,
                          const struct panvk_jm_compute_job_info *info,
                          void *job)
{
   const struct panvk_shader_variant *shader = info->shader;
   unsigned task_axis = MALI_TASK_AXIS_X;
   unsigned task_increment = 1;

   if (info->gpu_wg_count) {
      /* Pick the same conservative split as the CSF backend does for
       * indirect dispatches. The increment gets clamped by the job size
       * along the axis. */
      task_increment = pan_calc_workgroups_per_task(&shader->cs.local_size,
                                                    &phys_dev->kmod.dev->props);
   } else {
      panvk_per_arch(calculate_task_axis_and_increment)(
         shader, phys_dev, &info->wg_count, &task_axis, &task_increment);
   }

   pan_section_pack(job, COMPUTE_JOB, PAYLOAD, cfg) {
      cfg.workgroup_size_x = shader->cs.local_size.x;
      cfg.workgroup_size_y = shader->cs.local_size.y;
      cfg.workgroup_size_z = shader->cs.local_size.z;
      cfg.allow_merging_workgroups = shader->info.cs.allow_merging_workgroups;
      cfg.task_increment = task_increment;
      cfg.task_axis = task_axis;

      /* A GPU-patched job must be a valid job even before it is patched. */
      cfg.workgroup_count_x = info->gpu_wg_count ? 1 : info->wg_count.x;
      cfg.workgroup_count_y = info->gpu_wg_count ? 1 : info->wg_count.y;
      cfg.workgroup_count_z = info->gpu_wg_count ? 1 : info->wg_count.z;

      cfg.compute.resources = info->res_table;
      cfg.compute.shader = panvk_priv_mem_dev_addr(shader->spd);
      cfg.compute.thread_storage = info->tsd;
      cfg.compute.fau = info->fau;
      cfg.compute.fau_count = info->fau_count;
   }
}
#endif

/* What GPU-patched jobs are predicated on, see panlib_jm_predicate_pass() in
 * libpan/jm_patch.h. A null address means "always run". */
struct panvk_jm_predicate {
   uint64_t addr;
   uint32_t inverted;
};

/* The predicate the draws and dispatches of the command buffer are subject to
 * right now (rule 6). Every call to a kernel that patches a job of the
 * application passes what this returns. There is never one on Bifrost, whose
 * draw path doesn't predicate its jobs. */
static inline struct panvk_jm_predicate
panvk_jm_cmd_predicate(UNUSED const struct panvk_cmd_buffer *cmdbuf)
{
#if PAN_ARCH >= 9
   if (cmdbuf->state.cond_render.enabled) {
      return (struct panvk_jm_predicate){
         .addr = cmdbuf->state.cond_render.addr,
         .inverted = cmdbuf->state.cond_render.inverted,
      };
   }
#endif

   return (struct panvk_jm_predicate){0};
}

/* How many patchers panvk_jm_add_predicated_job() may queue for job_count
 * jobs, to reserve their job indices: as many as there are jobs if each of
 * them needs a table of its own, none without a predicate. */
static inline unsigned
panvk_jm_predicate_patcher_count(const struct panvk_cmd_buffer *cmdbuf,
                                 unsigned job_count)
{
   return panvk_jm_cmd_predicate(cmdbuf).addr ? job_count : 0;
}

#if PAN_ARCH >= 9
/* panvk_jm_add_predicated_job() when there is a predicate, see
 * jm/panvk_vX_cmd_cond_render.c. */
unsigned panvk_per_arch(jm_cond_render_add_job)(
   struct panvk_cmd_buffer *cmdbuf, enum mali_job_type type, unsigned flags,
   unsigned dep1, unsigned dep2, const struct pan_ptr *job);
#endif

/* Queue a job of a draw or dispatch of the application on the current batch:
 * panvk_jm_add_job(), and if the command buffer has a predicate the job only
 * runs when it passes (rule 6b). For jobs that no kernel patches; a job that
 * has a patcher is predicated by handing panvk_jm_cmd_predicate() to it.
 *
 * With a predicate, the job gets Suppress Prefetch and a dependency on the
 * patcher of its table: in slot 1 unless dep1 is a job that was queued after
 * the patcher, which is then a job of the table and waits for the patcher
 * itself. A dep1 from before the patcher is the job the patcher waits for.
 * One more job, the patcher, may be queued in front of this one, see
 * panvk_jm_predicate_patcher_count(). Returns the index of the job. */
static inline unsigned
panvk_jm_add_predicated_job(struct panvk_cmd_buffer *cmdbuf,
                            enum mali_job_type type, unsigned flags,
                            unsigned dep1, unsigned dep2,
                            const struct pan_ptr *job)
{
#if PAN_ARCH >= 9
   if (panvk_jm_cmd_predicate(cmdbuf).addr) {
      return panvk_per_arch(jm_cond_render_add_job)(cmdbuf, type, flags, dep1,
                                                    dep2, job);
   }
#endif

   return panvk_jm_add_job(cmdbuf->cur_batch, type, flags, dep1, dep2, job);
}

#endif
