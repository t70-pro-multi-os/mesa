/*
 * Copyright (C) 2018 Alyssa Rosenzweig
 * Copyright (C) 2020 Collabora Ltd.
 * Copyright © 2017 Intel Corporation
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "decode.h"

#include "drm-uapi/panfrost_drm.h"
#include "util/libsync.h"

#include "pan_cmdstream.h"
#include "pan_context.h"
#include "pan_fb_preload.h"
#include "pan_jm.h"
#include "pan_job.h"
#include "pan_trace.h"
#include "kmod/panfrost_kmod.h"

#if PAN_ARCH >= 6
#include "draw_helper.h"
#include "pan_poly.h"
#include "pan_precomp.h"
#endif

#if PAN_ARCH >= 10
#error "JM helpers are only used for gen < 10"
#endif

int
GENX(jm_init_batch)(struct panfrost_batch *batch)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   /* Reserve the framebuffer and local storage descriptors */
   batch->framebuffer =
#if PAN_ARCH == 4
      pan_pool_alloc_desc(&batch->pool.base, FRAMEBUFFER);
#else
      pan_pool_alloc_desc_aggregate(
         &batch->pool.base, PAN_DESC(FRAMEBUFFER), PAN_DESC(ZS_CRC_EXTENSION),
         PAN_DESC_ARRAY(MAX2(batch->key.nr_cbufs, 1), RENDER_TARGET));
#endif
   if (!batch->framebuffer.gpu)
      return -1;

#if PAN_ARCH == 9
   batch->jm.layers.count = panfrost_fb_layer_count(
      pan_device(batch->ctx->base.screen), &batch->key);
#else
   batch->jm.layers.count = 1;
#endif

#if PAN_ARCH >= 6
   batch->tls = pan_pool_alloc_desc(&batch->pool.base, LOCAL_STORAGE);
#else
   /* On Midgard, the TLS is embedded in the FB descriptor */
   batch->tls = batch->framebuffer;

   if (!batch->tls.cpu)
      return -1;

#if PAN_ARCH == 5
   struct mali_framebuffer_pointer_packed ptr;

   pan_pack(&ptr, FRAMEBUFFER_POINTER, cfg) {
      cfg.pointer = batch->framebuffer.gpu;
      cfg.render_target_count = 1; /* a necessary lie */
   }

   /* XXX: THIS IS A BUG, FIXME */
   batch->tls.gpu = ptr.opaque[0];
#endif
#endif

   return 0;
}

/* Status of the fence of a sync file: 1 when it signalled, 0 while it is
 * pending, the error of the job when it failed. A sync file whose status
 * cannot be read gives no information and counts as signalled.
 */
static int
jm_sync_file_status(int fd)
{
   struct sync_file_info info = {0};

   if (ioctl(fd, SYNC_IOC_FILE_INFO, &info))
      return 1;

   return info.status;
}

/* Bound on the sync files a context keeps open. Past it, the oldest pending
 * job is waited for, which has normally finished long before.
 */
#define JM_MAX_WATCHED_FENCES 64

/* Look at the fences of the jobs of the context, oldest first, remember a
 * failed job and forget the signalled fences. Unless all is set, stop at the
 * first pending fence.
 */
static void
jm_check_job_fences(struct panfrost_context *ctx, bool all)
{
   struct util_dynarray *fences = &ctx->jm.reset.fences;
   unsigned count = util_dynarray_num_elements(fences, int);
   int *fds = util_dynarray_begin(fences);
   unsigned kept = 0;
   bool stop = false;

   for (unsigned i = 0; i < count; i++) {
      int status = stop ? 0 : jm_sync_file_status(fds[i]);

      if (status == 0) {
         fds[kept++] = fds[i];
         stop = !all;
         continue;
      }

      /* After a job timeout, the scheduler cancels that job and the pending
       * jobs of its JM context on the same job slot. With a JM context of
       * its own, they are jobs of this context. A job also fails when it faults, but an MMU
       * fault disables the address space that all the contexts of the DRM
       * file share, so the jobs of other contexts running at that time
       * fault as well, and the cause is unknown.
       */
      if (status == -ECANCELED && ctx->jm.reset.own_jm_ctx)
         ctx->jm.reset.status = PIPE_GUILTY_CONTEXT_RESET;
      else if (status < 0 && ctx->jm.reset.status == PIPE_NO_RESET)
         ctx->jm.reset.status = PIPE_UNKNOWN_CONTEXT_RESET;

      close(fds[i]);
   }

   /* Shrinking keeps the storage. */
   fences->size = kept * sizeof(int);
}

static void
jm_watch_job_fence(struct panfrost_context *ctx, uint32_t syncobj)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct util_dynarray *fences = &ctx->jm.reset.fences;
   int fd = -1;

   jm_check_job_fences(ctx, false);

   if (util_dynarray_num_elements(fences, int) >= JM_MAX_WATCHED_FENCES) {
      sync_wait(*util_dynarray_element(fences, int, 0), -1);
      jm_check_job_fences(ctx, false);
   }

   if (!pan_kmod_sync_export_file(dev->kmod.dev, syncobj, &fd) && fd >= 0)
      util_dynarray_append(&ctx->jm.reset.fences, fd);
}

static enum pipe_reset_status
jm_get_device_reset_status(struct pipe_context *pctx)
{
   struct panfrost_context *ctx = pan_context(pctx);

   if (!ctx->jm.reset.enabled)
      return PIPE_NO_RESET;

   jm_check_job_fences(ctx, true);

   enum pipe_reset_status status = ctx->jm.reset.status;
   ctx->jm.reset.status = PIPE_NO_RESET;
   return status;
}

/* List the BOs a batch uses, for the kernel. The vertex/tiler chain and the
 * fragment job of a batch are submitted with the same list.
 */
static uint32_t *
jm_batch_bo_handles(struct panfrost_batch *batch, uint32_t *count)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   uint32_t *bo_handles;
   uint32_t n = 0;

   bo_handles = calloc(panfrost_pool_num_bos(&batch->pool) +
                          panfrost_pool_num_bos(&batch->invisible_pool) +
                          batch->num_bos + 2,
                       sizeof(*bo_handles));
   if (!bo_handles)
      return NULL;

   pan_bo_access *flags = util_dynarray_begin(&batch->bos);
   unsigned end_bo = util_dynarray_num_elements(&batch->bos, pan_bo_access);

   for (int i = 0; i < end_bo; ++i) {
      if (!flags[i])
         continue;

      assert(n < batch->num_bos);
      bo_handles[n++] = i;
      panfrost_context_report_bo_access(ctx, pan_lookup_bo(dev, i), flags[i]);
   }

   panfrost_pool_get_bo_handles(&batch->pool, bo_handles + n);
   n += panfrost_pool_num_bos(&batch->pool);
   panfrost_pool_get_bo_handles(&batch->invisible_pool, bo_handles + n);
   n += panfrost_pool_num_bos(&batch->invisible_pool);

   /* Add the tiler heap to the list of accessed BOs if the batch has at
    * least one tiler job. Tiler heap is written by tiler jobs and read
    * by fragment jobs (the polygon list is coming from this heap).
    */
   if (batch->jm.jobs.vtc_jc.first_tiler)
      bo_handles[n++] = panfrost_bo_handle(dev->tiler_heap);

   /* Always used on Bifrost, occassionally used on Midgard */
   bo_handles[n++] = panfrost_bo_handle(dev->sample_positions);

   *count = n;
   return bo_handles;
}

static int
jm_submit_jc(struct panfrost_batch *batch, uint64_t first_job_desc,
             uint32_t reqs, uint32_t out_sync, const uint32_t *bo_handles,
             uint32_t bo_handle_count)
{
   struct panfrost_context *ctx = batch->ctx;
   struct pipe_context *gallium = (struct pipe_context *)ctx;
   struct panfrost_device *dev = pan_device(gallium->screen);
   struct drm_panfrost_submit submit = {
      .jm_ctx_handle = ctx->jm.handle,
      .bo_handles = (uint64_t)(uintptr_t)bo_handles,
      .bo_handle_count = bo_handle_count,
   };
   uint32_t in_syncs[1];
   int ret;

   /* Every job of a context with reset notification needs a fence. */
   if (!out_sync && ctx->jm.reset.enabled)
      out_sync = ctx->jm.reset.syncobj;

   /* If we trace, we always need a syncobj, so make one of our own if we
    * weren't given one to use. Remember that we did so, so we can free it
    * after we're done but preventing double-frees if we were given a
    * syncobj */

   if (!out_sync && dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC))
      out_sync = ctx->syncobj;

   submit.out_sync = out_sync;
   submit.jc = first_job_desc;
   submit.requirements = reqs;

   if (ctx->in_sync_fd >= 0) {
      ret = pan_kmod_sync_import_file(dev->kmod.dev, ctx->in_sync_obj,
                                       ctx->in_sync_fd);

      /* Without the syncobj, the jobs can't wait for the fence on the GPU:
       * wait for it on the CPU instead. */
      if (ret)
         sync_wait(ctx->in_sync_fd, -1);
      else
         in_syncs[submit.in_sync_count++] = ctx->in_sync_obj;

      close(ctx->in_sync_fd);
      ctx->in_sync_fd = -1;
   }

   if (submit.in_sync_count)
      submit.in_syncs = (uintptr_t)in_syncs;

   if (ctx->is_noop)
      ret = 0;
   else
      ret = panfrost_kmod_submit(dev->kmod.dev, &submit);

   if (ret)
      return errno;

   if (ctx->jm.reset.enabled && !ctx->is_noop)
      jm_watch_job_fence(ctx, out_sync);

   /* Trace the job if we're doing that */
   if (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC)) {
      /* Wait so we can get errors reported back */
      ret = pan_kmod_sync_wait(dev->kmod.dev, &out_sync, 1, INT64_MAX, 0, NULL);
      if (ret)
         return errno;

      if (dev->debug & PAN_DBG_TRACE)
         pandecode_jc(dev->decode_ctx, submit.jc, panfrost_device_gpu_id(dev));

      if (dev->debug & PAN_DBG_DUMP)
         pandecode_dump_mappings(dev->decode_ctx);

      /* Jobs won't be complete if blackhole rendering, that's ok */
      if (!ctx->is_noop && dev->debug & PAN_DBG_SYNC)
         pandecode_abort_on_fault(dev->decode_ctx, submit.jc, panfrost_device_gpu_id(dev));
   }

   return 0;
}

/* Submit both vertex/tiler and fragment jobs for a batch, possibly with an
 * outsync corresponding to the later of the two (since there will be an
 * implicit dep between them) */

int
GENX(jm_submit_batch)(struct panfrost_batch *batch)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct pipe_screen *pscreen = batch->ctx->base.screen;
   struct panfrost_device *dev = pan_device(pscreen);
   bool has_draws = batch->jm.jobs.vtc_jc.first_job;
   bool has_tiler = batch->jm.jobs.vtc_jc.first_tiler;
   bool has_frag = panfrost_has_fragment_job(batch) && batch->jm.jobs.frag;
   uint32_t out_sync = batch->ctx->syncobj;
   uint32_t bo_handle_count;
   int ret = 0;

   unsigned reqs =
      batch->need_job_req_cycle_count ? PANFROST_JD_REQ_CYCLE_COUNT : 0;

   if (!has_draws && !has_frag)
      return 0;

   uint32_t *bo_handles = jm_batch_bo_handles(batch, &bo_handle_count);
   if (!bo_handles)
      return ENOMEM;

   /* Take the submit lock to make sure no tiler jobs from other context
    * are inserted between our tiler and fragment jobs, failing to do that
    * might result in tiler heap corruption.
    */
   if (has_tiler)
      pthread_mutex_lock(&dev->submit_lock);

   if (has_draws) {
      ret = jm_submit_jc(batch, batch->jm.jobs.vtc_jc.first_job, reqs,
                         has_frag ? 0 : out_sync, bo_handles,
                         bo_handle_count);

      if (ret)
         goto done;
   }

   if (has_frag) {
      ret = jm_submit_jc(batch, batch->jm.jobs.frag, reqs | PANFROST_JD_REQ_FS,
                         out_sync, bo_handles, bo_handle_count);
      if (ret)
         goto done;
   }

done:
   if (has_tiler)
      pthread_mutex_unlock(&dev->submit_lock);

   free(bo_handles);
   return ret;
}

void
GENX(jm_preload_fb)(struct panfrost_batch *batch, struct pan_fb_info *fb)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   struct pan_ptr preload_jobs[2];

   /* Each layer gets its frame shaders with its descriptor, see
    * jm_emit_layered_fbds(). */
   if (batch->jm.layers.count > 1)
      return;

   unsigned preload_job_count =
      GENX(pan_preload_fb)(&dev->fb_preload_cache, &batch->pool.base, fb,
                           batch->tls.gpu, preload_jobs);

   assert(PAN_ARCH < 6 || !preload_job_count);

   for (unsigned j = 0; j < preload_job_count; j++) {
      pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_TILER, false, false,
                     0, 0, &preload_jobs[j], true);
   }
}

#if PAN_ARCH == 9
/*
 * Layered framebuffers
 *
 * A layered framebuffer is rendered one layer at a time, the way PanVK
 * renders the layers of a render pass on JM: each layer has a tiler context
 * (jm_emit_tiler_desc()), a framebuffer descriptor with its frame shaders,
 * and a fragment job, the fragment jobs of the layers being chained. The
 * draws go to the tiler context of the first layer, but those whose vertex
 * stage writes gl_Layer, which are queued once per layer and filter the
 * primitives of the layer they are queued for (pan_jm_poly.c).
 *
 * The descriptor of a layer is the descriptor of a framebuffer whose
 * attachments are narrowed to that layer, so clears, frame shaders (which
 * then read a single layer) and write-back work as they do for a single
 * layer. Attachments can have fewer layers than the framebuffer, what goes
 * past their last layer is undefined: such an attachment keeps its place
 * in the tile buffer, but is neither loaded nor cleared nor written back.
 *
 * The tiler can also bin the primitives of several layers in one tiler
 * context, selecting the layer from the vertex stage output, which this
 * doesn't use.
 */
struct jm_layer_fb {
   struct pan_fb_info fb;
   struct pan_image_view rts[8];
   struct pan_image_view zs, s;
};

/* Narrow the view to one of its layers. Returns false if it has no such
 * layer, the view is then narrowed to its first one. */
static bool
jm_narrow_view(const struct pan_image_view *view, unsigned layer,
               struct pan_image_view *out)
{
   const bool has_layer = layer < pan_image_view_layer_or_3d_slice_count(view);

   *out = *view;
   out->first_layer_or_z_slice += has_layer ? layer : 0;
   out->last_layer_or_z_slice = out->first_layer_or_z_slice;
   return has_layer;
}

static void
jm_get_layer_fb(const struct pan_fb_info *fb, unsigned layer,
                struct jm_layer_fb *out)
{
   out->fb = *fb;

   for (unsigned i = 0; i < fb->rt_count; i++) {
      struct pan_fb_color_attachment *rt = &out->fb.rts[i];

      if (!rt->view)
         continue;

      if (!jm_narrow_view(rt->view, layer, &out->rts[i])) {
         rt->crc_state = NULL;
         rt->clear = false;
         rt->preload = false;
         rt->discard = true;
      }

      rt->view = &out->rts[i];
   }

   struct pan_fb_zs_attachment *zs = &out->fb.zs;
   bool zs_has_layer = true;

   if (fb->zs.view.zs) {
      zs_has_layer &= jm_narrow_view(fb->zs.view.zs, layer, &out->zs);
      zs->view.zs = &out->zs;
   }

   /* The stencil view is the depth view for a combined format */
   if (fb->zs.view.s && fb->zs.view.s == fb->zs.view.zs) {
      zs->view.s = &out->zs;
   } else if (fb->zs.view.s) {
      zs_has_layer &= jm_narrow_view(fb->zs.view.s, layer, &out->s);
      zs->view.s = &out->s;
   }

   if (!zs_has_layer) {
      zs->clear.z = zs->clear.s = false;
      zs->preload.z = zs->preload.s = false;
      zs->discard.z = zs->discard.s = true;
   }
}

static void
jm_emit_layered_fbds(struct panfrost_batch *batch, struct pan_fb_info *fb,
                     struct pan_tls_info *tls)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   const unsigned count = batch->jm.layers.count;
   const unsigned rt_descs = MAX2(batch->key.nr_cbufs, 1);
   struct jm_layer_fb layer_fb;

   /* The descriptors have the same layout, with a ZS/CRC extension if one of
    * them needs it. */
   bool has_zs_ext = fb->zs.view.zs || fb->zs.view.s;
   for (unsigned l = 0; l < count && !has_zs_ext; l++) {
      jm_get_layer_fb(fb, l, &layer_fb);
      has_zs_ext = GENX(pan_select_crc_rt)(&layer_fb.fb, fb->tile_size) >= 0;
   }

   const unsigned stride = pan_size(FRAMEBUFFER) +
                           (has_zs_ext ? pan_size(ZS_CRC_EXTENSION) : 0) +
                           (rt_descs * pan_size(RENDER_TARGET));
   STATIC_ASSERT(pan_size(ZS_CRC_EXTENSION) % pan_alignment(FRAMEBUFFER) == 0);
   STATIC_ASSERT(pan_size(RENDER_TARGET) % pan_alignment(FRAMEBUFFER) == 0);

   const struct pan_ptr descs = pan_pool_alloc_aligned(
      &batch->pool.base, (size_t)count * stride, pan_alignment(FRAMEBUFFER));
   if (!descs.cpu) {
      mesa_loge("jm_emit_layered_fbds failed");
      return;
   }

   const uint64_t tiler_ctxs = batch->tiler_ctx.valhall.desc;
   uint64_t tag = 0;

   for (unsigned l = 0; l < count; l++) {
      jm_get_layer_fb(fb, l, &layer_fb);

      struct pan_ptr preload_jobs[2];
      ASSERTED unsigned preload_job_count =
         GENX(pan_preload_fb)(&dev->fb_preload_cache, &batch->pool.base,
                              &layer_fb.fb, batch->tls.gpu, preload_jobs);
      assert(!preload_job_count);

      /* A tiler context with a single layer, whose descriptor is the
       * descriptor of layer 0 of the narrowed framebuffer. A batch without
       * tiler jobs has no tiler context. */
      const struct pan_tiler_context tiler_ctx = {
         .valhall.desc = tiler_ctxs ? tiler_ctxs + ((uint64_t)l *
                                                   pan_size(TILER_CONTEXT))
                                    : 0,
      };

      uint8_t *fbd = (uint8_t *)descs.cpu + ((size_t)l * stride);
      uint8_t *ext = fbd + pan_size(FRAMEBUFFER);
      const struct pan_fbd_descs fb_descs = {
         .fbd = (void *)fbd,
         .zs_crc = has_zs_ext ? (void *)ext : NULL,
         .rts = (void *)(ext + (has_zs_ext ? pan_size(ZS_CRC_EXTENSION) : 0)),
      };

      tag = GENX(pan_emit_fbd)(&layer_fb.fb, 0, tls, &tiler_ctx, &fb_descs);
   }

   batch->jm.layers.fbds = descs.gpu;
   batch->jm.layers.fbd_stride = stride;
   batch->jm.layers.fbd_tag = tag;
}
#endif

void
GENX(jm_emit_fbds)(struct panfrost_batch *batch, struct pan_fb_info *fb,
                   struct pan_tls_info *tls)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

#if PAN_ARCH == 9
   if (batch->jm.layers.count > 1) {
      jm_emit_layered_fbds(batch, fb, tls);
      return;
   }
#endif

#if PAN_ARCH >= 5
   const int crc_rt = GENX(pan_select_crc_rt)(fb, fb->tile_size);
   const bool has_zs_ext = (fb->zs.view.zs || fb->zs.view.s || crc_rt >= 0);
#endif

   const struct pan_fbd_descs fb_descs = {
      .fbd = batch->framebuffer.cpu,
#if PAN_ARCH >= 5
      .zs_crc =
         has_zs_ext ? batch->framebuffer.cpu + pan_size(FRAMEBUFFER) : NULL,
      .rts = has_zs_ext ? batch->framebuffer.cpu + pan_size(FRAMEBUFFER) +
                             pan_size(ZS_CRC_EXTENSION)
                        : batch->framebuffer.cpu + pan_size(FRAMEBUFFER),
#endif
   };
   batch->framebuffer.gpu |=
      GENX(pan_emit_fbd)(fb, 0, tls, &batch->tiler_ctx, &fb_descs);
}

void
GENX(jm_emit_fragment_job)(struct panfrost_batch *batch,
                           const struct pan_fb_info *pfb)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

#if PAN_ARCH == 9
   /* One fragment job per layer, in a chain */
   if (batch->jm.layers.count > 1) {
      struct pan_jc frag_jc = {0};

      if (!batch->jm.layers.fbds)
         return;

      for (unsigned l = 0; l < batch->jm.layers.count; l++) {
         struct pan_ptr job =
            pan_pool_alloc_desc(&batch->pool.base, FRAGMENT_JOB);
         if (!job.cpu) {
            mesa_loge("jm_emit_fragment_job failed");
            break;
         }

         const uint64_t fbd =
            batch->jm.layers.fbds +
            ((uint64_t)l * batch->jm.layers.fbd_stride);

         GENX(pan_emit_fragment_job_payload)
         (pfb, fbd | batch->jm.layers.fbd_tag, job.cpu);

         pan_jc_add_job(&frag_jc, MALI_JOB_TYPE_FRAGMENT, false, false, 0, 0,
                        &job, false);
      }

      batch->jm.jobs.frag = frag_jc.first_job;
      return;
   }
#endif

   struct pan_ptr transfer =
      pan_pool_alloc_desc(&batch->pool.base, FRAGMENT_JOB);

   GENX(pan_emit_fragment_job_payload)
   (pfb, batch->framebuffer.gpu, transfer.cpu);

   pan_section_pack(transfer.cpu, FRAGMENT_JOB, HEADER, header) {
      header.type = MALI_JOB_TYPE_FRAGMENT;
      header.index = 1;
   }

   batch->jm.jobs.frag = transfer.gpu;
}

#if PAN_ARCH == 9
static void
jm_emit_shader_env(struct panfrost_batch *batch,
                   struct MALI_SHADER_ENVIRONMENT *cfg,
                   mesa_shader_stage stage, uint64_t shader_ptr)
{
   cfg->resources = panfrost_emit_resources(batch, stage);
   cfg->thread_storage = batch->tls.gpu;
   cfg->shader = shader_ptr;

   /* Each entry of FAU is 64-bits */
   cfg->fau = batch->push_uniforms[stage];
   cfg->fau_count = DIV_ROUND_UP(batch->nr_push_uniforms[stage], 2);
}
#endif

void
GENX(jm_launch_grid)(struct panfrost_batch *batch,
                     const struct pipe_grid_info *info)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct pan_ptr t = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);

   /* Invoke according to the grid info */

   unsigned num_wg[3] = {info->grid[0], info->grid[1], info->grid[2]};

   if (info->indirect)
      num_wg[0] = num_wg[1] = num_wg[2] = 1;

#if PAN_ARCH <= 7
   pan_pack_work_groups_compute(pan_section_ptr(t.cpu, COMPUTE_JOB, INVOCATION),
                                num_wg[0], num_wg[1], num_wg[2], info->block[0],
                                info->block[1], info->block[2], false,
                                info->indirect != NULL);

   pan_section_pack(t.cpu, COMPUTE_JOB, PARAMETERS, cfg) {
      cfg.job_task_split = util_logbase2_ceil(info->block[0] + 1) +
                           util_logbase2_ceil(info->block[1] + 1) +
                           util_logbase2_ceil(info->block[2] + 1);
   }

   pan_section_pack(t.cpu, COMPUTE_JOB, DRAW, cfg) {
      cfg.state = batch->rsd[MESA_SHADER_COMPUTE];
      cfg.attributes = batch->attribs[MESA_SHADER_COMPUTE];
      cfg.attribute_buffers = batch->attrib_bufs[MESA_SHADER_COMPUTE];
      cfg.thread_storage = batch->tls.gpu;
      cfg.uniform_buffers = batch->uniform_buffers[MESA_SHADER_COMPUTE];
      cfg.push_uniforms = batch->push_uniforms[MESA_SHADER_COMPUTE];
      cfg.textures = batch->textures[MESA_SHADER_COMPUTE];
      cfg.samplers = batch->samplers[MESA_SHADER_COMPUTE];
   }

#if PAN_ARCH == 4
   pan_section_pack(t.cpu, COMPUTE_JOB, COMPUTE_PADDING, cfg)
      ;
#endif
#else
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *cs = ctx->prog[MESA_SHADER_COMPUTE];

   pan_section_pack(t.cpu, COMPUTE_JOB, PAYLOAD, cfg) {
      cfg.workgroup_size_x = info->block[0];
      cfg.workgroup_size_y = info->block[1];
      cfg.workgroup_size_z = info->block[2];

      cfg.workgroup_count_x = num_wg[0];
      cfg.workgroup_count_y = num_wg[1];
      cfg.workgroup_count_z = num_wg[2];

      jm_emit_shader_env(batch, &cfg.compute, MESA_SHADER_COMPUTE,
                         batch->rsd[MESA_SHADER_COMPUTE]);

      /* Workgroups may be merged if the shader does not use barriers
       * or shared memory. This condition is checked against the
       * static shared_size at compile-time. We need to check the
       * variable shared size at launch_grid time, because the
       * compiler doesn't know about that.
       */
      cfg.allow_merging_workgroups = cs->info.cs.allow_merging_workgroups &&
                                     (info->variable_shared_mem == 0);

      cfg.task_increment = 1;
      cfg.task_axis = MALI_TASK_AXIS_Z;
   }
#endif

   unsigned indirect_dep = 0;
#if PAN_GPU_SUPPORTS_DISPATCH_INDIRECT
   if (info->indirect) {
      uint64_t indirect_buffer_addr =
         pan_resource(info->indirect)->plane.base + info->indirect_offset;

      /* We redirect write to memory sink for null pointers */
      uint64_t num_wg_sysval_x = batch->num_wg_sysval[0] ? batch->num_wg_sysval[0] : 0x8ull << 60;
      uint64_t num_wg_sysval_y = batch->num_wg_sysval[1] ? batch->num_wg_sysval[1] : 0x8ull << 60;
      uint64_t num_wg_sysval_z = batch->num_wg_sysval[2] ? batch->num_wg_sysval[2] : 0x8ull << 60;
      panlib_indirect_dispatch(
         batch, panlib_1d(1), PANLIB_BARRIER_JM_SUPPRESS_PREFETCH,
         indirect_buffer_addr, info->block[0], info->block[1], info->block[2],
         t.gpu, num_wg_sysval_x, num_wg_sysval_y, num_wg_sysval_z,
         0 /* no predicate */, 0);
      indirect_dep = batch->jm.jobs.vtc_jc.job_index;
   }
#endif

   batch->jm.last_compute_job = pan_jc_add_job(
      &batch->jm.jobs.vtc_jc,
      info->indirect ? MALI_JOB_TYPE_NOT_STARTED : MALI_JOB_TYPE_COMPUTE, true,
      false, indirect_dep, 0, &t, false);
}

#if PAN_ARCH >= 6
static uint64_t
jm_emit_tiler_desc(struct panfrost_batch *batch)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   uint64_t tiler_desc = PAN_ARCH >= 9 ? batch->tiler_ctx.valhall.desc
                                       : batch->tiler_ctx.bifrost.desc;

   /* Each layer has a tiler context, the one of layer N is the Nth of an
    * array (see panfrost_jm_batch::layers). */
   const uint64_t layer_offset =
      (uint64_t)batch->jm.layers.current * pan_size(TILER_CONTEXT);
   assert(batch->jm.layers.current < batch->jm.layers.count);

   if (tiler_desc)
      return tiler_desc + layer_offset;

   struct pan_ptr t = pan_pool_alloc_desc(&batch->pool.base, TILER_HEAP);

   pan_cast_and_pack(t.cpu, TILER_HEAP, heap) {
      heap.size = panfrost_bo_size(dev->tiler_heap);
      heap.base = dev->tiler_heap->ptr.gpu;
      heap.bottom = dev->tiler_heap->ptr.gpu;
      heap.top = dev->tiler_heap->ptr.gpu + panfrost_bo_size(dev->tiler_heap);
   }

   uint64_t heap = t.gpu;
   ASSERTED unsigned max_levels = dev->tiler_features.max_levels;
   assert(max_levels >= 2);

   STATIC_ASSERT(pan_size(TILER_CONTEXT) % pan_alignment(TILER_CONTEXT) == 0);
   t = pan_pool_alloc_desc_array(&batch->pool.base, batch->jm.layers.count,
                                 TILER_CONTEXT);

   /* The tiler contexts of the layers only differ by their primitive lists,
    * which the tiler fills. The descriptors are written once in CPU memory
    * and copied, the pool is write-combined. */
   struct mali_tiler_context_packed tiler_tmpl;
   pan_pack(&tiler_tmpl, TILER_CONTEXT, tiler) {
      /* On JM, we don't care of passing the tile_size as it only matters for v12+ */
      tiler.hierarchy_mask = GENX(pan_select_tiler_hierarchy_mask)(
         batch->key.width, batch->key.height, dev->tiler_features.max_levels, 0,
         panfrost_bo_size(dev->tiler_heap));

      tiler.fb_width = batch->key.width;
      tiler.fb_height = batch->key.height;
      tiler.heap = heap;
      tiler.sample_pattern =
         pan_sample_pattern(util_framebuffer_get_num_samples(&batch->key));
#if PAN_ARCH >= 9
      tiler.first_provoking_vertex =
         batch->first_provoking_vertex == U_TRISTATE_YES;
#endif
   }

   for (unsigned i = 0; i < batch->jm.layers.count; i++) {
      memcpy((uint8_t *)t.cpu + ((size_t)i * pan_size(TILER_CONTEXT)),
             &tiler_tmpl, sizeof(tiler_tmpl));
   }

   if (PAN_ARCH >= 9)
      batch->tiler_ctx.valhall.desc = t.gpu;
   else
      batch->tiler_ctx.bifrost.desc = t.gpu;

   return t.gpu + layer_offset;
}
#endif

#if PAN_ARCH <= 7
static inline void
jm_emit_draw_descs(struct panfrost_batch *batch, struct MALI_DRAW *d,
                   mesa_shader_stage st)
{
   d->offset_start = batch->ctx->offset_start;
   d->instance_size =
      batch->ctx->instance_count > 1 ? batch->ctx->padded_count : 1;

   d->uniform_buffers = batch->uniform_buffers[st];
   d->push_uniforms = batch->push_uniforms[st];
   d->textures = batch->textures[st];
   d->samplers = batch->samplers[st];
}

static void
jm_emit_vertex_draw(struct panfrost_batch *batch,
                    struct mali_draw_packed *section)
{
   pan_pack(section, DRAW, cfg) {
      cfg.state = batch->rsd[MESA_SHADER_VERTEX];
      cfg.attributes = batch->attribs[MESA_SHADER_VERTEX];
      cfg.attribute_buffers = batch->attrib_bufs[MESA_SHADER_VERTEX];
      cfg.varyings = batch->varyings.vs;
      cfg.varying_buffers = cfg.varyings ? batch->varyings.bufs : 0;
      cfg.thread_storage = batch->tls.gpu;
      jm_emit_draw_descs(batch, &cfg, MESA_SHADER_VERTEX);
   }
}

static void
jm_emit_vertex_job(struct panfrost_batch *batch,
                   const struct pipe_draw_info *info, void *invocation_template,
                   void *job)
{
   void *section = pan_section_ptr(job, COMPUTE_JOB, INVOCATION);
   memcpy(section, invocation_template, pan_size(INVOCATION));

   pan_section_pack(job, COMPUTE_JOB, PARAMETERS, cfg) {
      cfg.job_task_split = 5;
   }

   section = pan_section_ptr(job, COMPUTE_JOB, DRAW);
   jm_emit_vertex_draw(batch, section);

#if PAN_ARCH == 4
   pan_section_pack(job, COMPUTE_JOB, COMPUTE_PADDING, cfg)
      ;
#endif
}
#endif /* PAN_ARCH <= 7 */

#if PAN_ARCH == 9
/* The tessellator generates triangles with a winding of its own, which the
 * hardware variant of the evaluation shader keeps when nothing comes behind
 * it: the rasterizer is told what the front face is then. The tessellation
 * coordinates of OpenGL have their origin in the lower left corner, which
 * flips the winding the evaluation shader asks for. */
static bool
jm_tess_flips_front_face(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *tes =
      ctx->uncompiled[MESA_SHADER_TESS_EVAL];

   return tes && !ctx->uncompiled[MESA_SHADER_GEOMETRY] && !tes->tess->ccw;
}
#endif

static void
jm_emit_tiler_draw(struct mali_draw_packed *out, struct panfrost_batch *batch,
                   bool fs_required, enum mesa_prim prim,
                   struct pan_ptr *vertex_array)
{
   struct panfrost_context *ctx = batch->ctx;
   struct pipe_rasterizer_state *rast = &ctx->rasterizer->base;
   bool polygon = (prim == MESA_PRIM_TRIANGLES);

   pan_pack(out, DRAW, cfg) {
      /*
       * From the Gallium documentation,
       * pipe_rasterizer_state::cull_face "indicates which faces of
       * polygons to cull". Points and lines are not considered
       * polygons and should be drawn even if all faces are culled.
       * The hardware does not take primitive type into account when
       * culling, so we need to do that check ourselves.
       */
#if PAN_ARCH == 9
      cfg.flags_0.cull_front_face = polygon && (rast->cull_face & PIPE_FACE_FRONT);
      cfg.flags_0.cull_back_face = polygon && (rast->cull_face & PIPE_FACE_BACK);
      cfg.flags_0.front_face_ccw =
         rast->front_ccw ^ jm_tess_flips_front_face(ctx);
#else
      cfg.cull_front_face = polygon && (rast->cull_face & PIPE_FACE_FRONT);
      cfg.cull_back_face = polygon && (rast->cull_face & PIPE_FACE_BACK);
      cfg.front_face_ccw = rast->front_ccw;
#endif

      if (panfrost_occlusion_query_active(ctx)) {
#if PAN_ARCH == 9
         if (ctx->occlusion_query->type == PIPE_QUERY_OCCLUSION_COUNTER)
            cfg.flags_0.occlusion_query = MALI_OCCLUSION_MODE_COUNTER;
         else
            cfg.flags_0.occlusion_query = MALI_OCCLUSION_MODE_PREDICATE;
#else
         if (ctx->occlusion_query->type == PIPE_QUERY_OCCLUSION_COUNTER)
            cfg.occlusion_query = MALI_OCCLUSION_MODE_COUNTER;
         else
            cfg.occlusion_query = MALI_OCCLUSION_MODE_PREDICATE;
#endif

         struct panfrost_resource *rsrc =
            pan_resource(ctx->occlusion_query->rsrc);
         cfg.occlusion = rsrc->plane.base;
         panfrost_batch_write_rsrc(ctx->batch[PANFROST_BATCH_RENDER], rsrc);
      }

#if PAN_ARCH >= 9
      struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];

      cfg.flags_0.multisample_enable = rast->multisample;
      cfg.flags_1.sample_mask = rast->multisample ? ctx->sample_mask : 0xFFFF;

      /* Use per-sample shading if required by API Also use it when a
       * blend shader is used with multisampling, as this is handled
       * by a single ST_TILE in the blend shader with the current
       * sample ID, requiring per-sample shading.
       */
      cfg.flags_0.evaluate_per_sample =
         (rast->multisample &&
          ((ctx->min_samples > 1) || ctx->valhall_has_blend_shader));

      cfg.flags_0.aligned_line_ends = !rast->line_rectangular;

      cfg.vertex_array.packet = true;
      if (vertex_array) {
         cfg.vertex_array.pointer = vertex_array->gpu;
         cfg.vertex_array.vertex_packet_stride =
            PAN_RUN_FULLSCREEN_PACKET_STRIDE;
         cfg.vertex_array.vertex_attribute_stride =
            PAN_RUN_FULLSCREEN_ATTRIB_STRIDE;
      }

      cfg.minimum_z = batch->minimum_z;
      cfg.maximum_z = batch->maximum_z;

      cfg.depth_stencil = batch->depth_stencil;

      if (prim == MESA_PRIM_LINES && rast->line_smooth)
         cfg.flags_0.multisample_enable = true;

      if (fs_required) {
         bool has_oq = panfrost_occlusion_query_active(ctx);

         struct pan_earlyzs_state earlyzs = pan_earlyzs_get(
            fs->earlyzs, ctx->depth_stencil->writes_zs || has_oq,
            ctx->blend->base.alpha_to_coverage,
            ctx->depth_stencil->zs_always_passes,
            panfrost_fs_zs_tilebuf_read(fs));

         cfg.flags_0.pixel_kill_operation = earlyzs.kill;
         cfg.flags_0.zs_update_operation = earlyzs.update;

         cfg.flags_0.allow_forward_pixel_to_kill =
            pan_allow_forward_pixel_to_kill(ctx, fs);

         /* early ZS check for FPK is performed by HW on v7+ */
         cfg.flags_0.allow_forward_pixel_to_be_killed =
            !fs->info.writes_global &&
            ((PAN_ARCH > 6) || earlyzs.kill != MALI_PIXEL_KILL_FORCE_LATE);

         /* Mask of render targets that may be written. A render
          * target may be written if the fragment shader writes
          * to it AND it actually exists. If the render target
          * doesn't actually exist, the blend descriptor will be
          * OFF so it may be omitted from the mask (unless pixel
          * local storage is on).
          *
          * Only set when there is a fragment shader, since
          * otherwise no colour updates are possible.
          */
         cfg.flags_1.render_target_mask = ctx->fb_rt_mask;
         if (!ctx->pipe_framebuffer.pls_enabled)
            cfg.flags_1.render_target_mask &=
               fs->info.outputs_written >> FRAG_RESULT_DATA0;

         /* Also use per-sample shading if required by the shader
          */
         cfg.flags_0.evaluate_per_sample |=
            (fs->info.fs.sample_shading && rast->multisample);

         /* Unlike Bifrost, alpha-to-coverage must be included in
          * this identically-named flag. Confusing, isn't it?
          */
         cfg.flags_0.shader_modifies_coverage =
            fs->info.fs.writes_coverage || fs->info.fs.can_discard ||
            ctx->blend->base.alpha_to_coverage;

         /* Blend descriptors are only accessed by a BLEND
          * instruction on Valhall. It follows that if the
          * fragment shader is omitted, we may also emit the
          * blend descriptors.
          */
         cfg.blend = batch->blend;
         cfg.blend_count = MAX2(batch->key.nr_cbufs, 1);
         cfg.flags_0.alpha_to_coverage = ctx->blend->base.alpha_to_coverage;

         cfg.flags_0.overdraw_alpha0 = panfrost_overdraw_alpha(ctx, 0);
         cfg.flags_0.overdraw_alpha1 = panfrost_overdraw_alpha(ctx, 1);

         jm_emit_shader_env(batch, &cfg.shader, MESA_SHADER_FRAGMENT,
                            batch->rsd[MESA_SHADER_FRAGMENT]);
      } else {
         /* These operations need to be FORCE to benefit from the
          * depth-only pass optimizations.
          */
         cfg.flags_0.pixel_kill_operation = MALI_PIXEL_KILL_FORCE_EARLY;
         cfg.flags_0.zs_update_operation = MALI_PIXEL_KILL_FORCE_EARLY;

         /* No shader and no blend => no shader or blend
          * reasons to disable FPK. The only FPK-related state
          * not covered is alpha-to-coverage which we don't set
          * without blend.
          */
         cfg.flags_0.allow_forward_pixel_to_kill = true;

         /* No shader => no shader side effects */
         cfg.flags_0.allow_forward_pixel_to_be_killed = true;

         /* Alpha isn't written so these are vacuous */
         cfg.flags_0.overdraw_alpha0 = true;
         cfg.flags_0.overdraw_alpha1 = true;
      }
#else
      cfg.position = batch->varyings.pos;
      cfg.state = batch->rsd[MESA_SHADER_FRAGMENT];
      cfg.attributes = batch->attribs[MESA_SHADER_FRAGMENT];
      cfg.attribute_buffers = batch->attrib_bufs[MESA_SHADER_FRAGMENT];
      cfg.viewport = batch->viewport;
      cfg.varyings = batch->varyings.fs;
      cfg.varying_buffers = cfg.varyings ? batch->varyings.bufs : 0;
      cfg.thread_storage = batch->tls.gpu;

      /* For all primitives but lines DRAW.flat_shading_vertex must
       * be set to 0 and the provoking vertex is selected with the
       * PRIMITIVE.first_provoking_vertex field.
       */
      if (prim == MESA_PRIM_LINES) {
         /* The logic is inverted across arches. */
         cfg.flat_shading_vertex = rast->flatshade_first ^ (PAN_ARCH <= 5);
      }

      jm_emit_draw_descs(batch, &cfg, MESA_SHADER_FRAGMENT);
#endif
   }
}

/* Packs a primitive descriptor, mostly common between Midgard/Bifrost tiler
 * jobs and Valhall IDVS jobs
 */
static void
jm_emit_primitive(struct panfrost_batch *batch,
                  const struct pipe_draw_info *info,
                  const struct pipe_draw_start_count_bias *draw,
                  bool secondary_shader, struct mali_primitive_packed *out)
{
   struct panfrost_context *ctx = batch->ctx;
   UNUSED struct pipe_rasterizer_state *rast = &ctx->rasterizer->base;

   pan_pack(out, PRIMITIVE, cfg) {
      cfg.draw_mode = pan_draw_mode(info->mode);
      if (panfrost_writes_point_size(ctx))
         cfg.point_size_array_format = MALI_POINT_SIZE_ARRAY_FORMAT_FP16;

#if PAN_ARCH <= 8
      /* For line primitives, PRIMITIVE.first_provoking_vertex must
       * be set to true and the provoking vertex is selected with
       * DRAW.flat_shading_vertex.
       */
      if (u_reduced_prim(info->mode) == MESA_PRIM_LINES)
         cfg.first_provoking_vertex = true;
      else
         cfg.first_provoking_vertex = rast->flatshade_first;

      if (panfrost_is_implicit_prim_restart(info)) {
         cfg.primitive_restart = MALI_PRIMITIVE_RESTART_IMPLICIT;
      } else if (info->primitive_restart) {
         cfg.primitive_restart = MALI_PRIMITIVE_RESTART_EXPLICIT;
         cfg.primitive_restart_index = info->restart_index;
      }

      cfg.job_task_split = 6;
#else
      struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];

      cfg.allow_rotating_primitives = allow_rotating_primitives(fs, info);
      cfg.primitive_restart = info->primitive_restart;

      /* gl_PrimitiveID of the fragment shader is the primitive counter of
       * the tiler. When a geometry shader writes it, the linker makes it an
       * ordinary flat varying. */
      cfg.primitive_index_enable = fs->info.fs.reads_primitive_id;

      /* Non-fixed restart indices should have been lowered */
      assert(!cfg.primitive_restart || panfrost_is_implicit_prim_restart(info));
#endif

      cfg.low_depth_cull = rast->depth_clip_near;
      cfg.high_depth_cull = rast->depth_clip_far;

      cfg.index_count = draw->count;
      cfg.index_type = panfrost_translate_index_size(info->index_size);

      if (PAN_ARCH >= 9) {
         /* Base vertex offset on Valhall is used for both
          * indexed and non-indexed draws, in a simple way for
          * either. Handle both cases.
          */
         if (cfg.index_type)
            cfg.base_vertex_offset = draw->index_bias;
         else
            cfg.base_vertex_offset = draw->start;

         /* Indices are moved outside the primitive descriptor
          * on Valhall, so we don't need to set that here
          */
      } else if (cfg.index_type) {
         cfg.base_vertex_offset = (int64_t)draw->index_bias - ctx->offset_start;

#if PAN_ARCH <= 7
         cfg.indices = batch->indices;
#endif
      }

#if PAN_ARCH >= 6
      cfg.secondary_shader = secondary_shader;
#endif
   }
}

#if PAN_ARCH == 9
void
GENX(jm_emit_malloc_vertex_job)(struct panfrost_batch *batch,
                                const struct pipe_draw_info *info,
                                const struct pipe_draw_start_count_bias *draw,
                                bool secondary_shader, void *job)
{
   struct panfrost_context *ctx = batch->ctx;
   const mesa_shader_stage vs_stage = panfrost_hw_vs_stage(ctx);
   struct panfrost_compiled_shader *vs = ctx->prog[vs_stage];
   struct panfrost_compiled_shader *fs = ctx->prog[MESA_SHADER_FRAGMENT];

   bool fs_required = panfrost_fs_required(
      fs, ctx->blend, &ctx->pipe_framebuffer, ctx->depth_stencil);

   /* Varying shaders only feed data to the fragment shader, so if we omit
    * the fragment shader, we should omit the varying shader too.
    */
   secondary_shader &= fs_required;

   jm_emit_primitive(batch, info, draw, secondary_shader,
                     pan_section_ptr(job, MALLOC_VERTEX_JOB, PRIMITIVE));

   pan_section_pack(job, MALLOC_VERTEX_JOB, INSTANCE_COUNT, cfg) {
      cfg.count = info->instance_count;
   }

   pan_section_pack(job, MALLOC_VERTEX_JOB, ALLOCATION, cfg) {
      if (secondary_shader) {
         unsigned sz = vs->info.varyings.formats.generic_size_B;
         cfg.vertex_packet_stride = sz + 16;
         cfg.vertex_attribute_stride = sz;
      } else {
         /* Hardware requirement for "no varyings" */
         cfg.vertex_packet_stride = 16;
         cfg.vertex_attribute_stride = 0;
      }
   }

   pan_section_pack(job, MALLOC_VERTEX_JOB, TILER, cfg) {
      cfg.address = jm_emit_tiler_desc(batch);
   }

   STATIC_ASSERT(sizeof(batch->scissor) == pan_size(SCISSOR));
   memcpy(pan_section_ptr(job, MALLOC_VERTEX_JOB, SCISSOR), &batch->scissor,
          pan_size(SCISSOR));

   panfrost_emit_primitive_size(
      ctx, info->mode == MESA_PRIM_POINTS, 0,
      pan_section_ptr(job, MALLOC_VERTEX_JOB, PRIMITIVE_SIZE));

   pan_section_pack(job, MALLOC_VERTEX_JOB, INDICES, cfg) {
      cfg.address = batch->indices;
   }

   jm_emit_tiler_draw(pan_section_ptr(job, MALLOC_VERTEX_JOB, DRAW), batch,
                      fs_required, u_reduced_prim(info->mode), NULL);

   pan_section_pack(job, MALLOC_VERTEX_JOB, POSITION, cfg) {
      jm_emit_shader_env(batch, &cfg, vs_stage,
                         panfrost_get_position_shader(batch, info));
   }

   pan_section_pack(job, MALLOC_VERTEX_JOB, VARYING, cfg) {
      /* If a varying shader is used, we configure it with the same
       * state as the position shader for backwards compatible
       * behaviour with Bifrost. This could be optimized.
       */
      if (!secondary_shader)
         continue;

      jm_emit_shader_env(batch, &cfg, vs_stage,
                         panfrost_get_varying_shader(batch));
   }
}
#endif

#if PAN_ARCH <= 7
static void
jm_emit_tiler_job(struct panfrost_batch *batch,
                  const struct pipe_draw_info *info,
                  const struct pipe_draw_start_count_bias *draw,
                  void *invocation_template, bool secondary_shader, void *job)
{
   struct panfrost_context *ctx = batch->ctx;

   void *section = pan_section_ptr(job, TILER_JOB, INVOCATION);
   memcpy(section, invocation_template, pan_size(INVOCATION));

   jm_emit_primitive(batch, info, draw, secondary_shader,
                     pan_section_ptr(job, TILER_JOB, PRIMITIVE));

   void *prim_size = pan_section_ptr(job, TILER_JOB, PRIMITIVE_SIZE);
   enum mesa_prim prim = u_reduced_prim(info->mode);

#if PAN_ARCH >= 6
   pan_section_pack(job, TILER_JOB, TILER, cfg) {
      cfg.address = jm_emit_tiler_desc(batch);
   }

   pan_section_pack(job, TILER_JOB, PADDING, cfg)
      ;
#endif

   jm_emit_tiler_draw(pan_section_ptr(job, TILER_JOB, DRAW), batch, true,
                      prim, NULL);

   panfrost_emit_primitive_size(ctx, prim == MESA_PRIM_POINTS,
                                batch->varyings.psiz, prim_size);
}
#endif

void
GENX(jm_launch_xfb)(struct panfrost_batch *batch,
                    const struct pipe_draw_info *info, unsigned count)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct pan_ptr t = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);

#if PAN_ARCH == 9
   pan_section_pack(t.cpu, COMPUTE_JOB, PAYLOAD, cfg) {
      cfg.workgroup_size_x = 1;
      cfg.workgroup_size_y = 1;
      cfg.workgroup_size_z = 1;

      cfg.workgroup_count_x = count;
      cfg.workgroup_count_y = info->instance_count;
      cfg.workgroup_count_z = 1;

      jm_emit_shader_env(batch, &cfg.compute, MESA_SHADER_VERTEX,
                         batch->rsd[MESA_SHADER_VERTEX]);

      /* TODO: Indexing. Also, this is a legacy feature... */
      cfg.compute.attribute_offset = batch->ctx->offset_start;

      /* Transform feedback shaders do not use barriers or shared
       * memory, so we may merge workgroups.
       */
      cfg.allow_merging_workgroups = true;
      cfg.task_increment = 1;
      cfg.task_axis = MALI_TASK_AXIS_Z;
   }
#else
   struct mali_invocation_packed invocation;

   pan_pack_work_groups_compute(&invocation, 1, count, info->instance_count, 1,
                                1, 1, PAN_ARCH <= 5, false);

   /* No varyings on XFB compute jobs. */
   uint64_t saved_vs_varyings = batch->varyings.vs;

   batch->varyings.vs = 0;
   jm_emit_vertex_job(batch, info, &invocation, t.cpu);
   batch->varyings.vs = saved_vs_varyings;

#endif
   enum mali_job_type job_type = MALI_JOB_TYPE_COMPUTE;
#if PAN_ARCH <= 5
   job_type = MALI_JOB_TYPE_VERTEX;
#endif
   batch->jm.last_compute_job = pan_jc_add_job(
      &batch->jm.jobs.vtc_jc, job_type, true, false, 0, 0, &t, false);
}

#if PAN_ARCH < 9
/*
 * Push jobs required for the rasterization pipeline. If there are side effects
 * from the vertex shader, these are handled ahead-of-time with a compute
 * shader. This function should not be called if rasterization is skipped.
 */
static void
jm_push_vertex_tiler_jobs(struct panfrost_batch *batch,
                          const struct pan_ptr *vertex_job,
                          const struct pan_ptr *tiler_job)
{
   unsigned vertex =
      pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_VERTEX, false, false,
                     0, 0, vertex_job, false);

   pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_TILER, false, false,
                  vertex, 0, tiler_job, false);
}
#endif

void
GENX(jm_launch_draw)(struct panfrost_batch *batch,
                     const struct pipe_draw_info *info, unsigned drawid_offset,
                     const struct pipe_draw_start_count_bias *draw,
                     unsigned vertex_count)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   bool secondary_shader = vs->info.vs.secondary_enable;
   bool idvs = vs->info.vs.idvs;

#if PAN_ARCH <= 7
   struct mali_invocation_packed invocation;
   if (info->instance_count > 1) {
      pan_pack_work_groups_compute(&invocation, 1, vertex_count,
                                   info->instance_count, 1, 1, 1, true, false);
   } else {
      pan_pack(&invocation, INVOCATION, cfg) {
         cfg.invocations = vertex_count - 1;
         cfg.size_y_shift = 0;
         cfg.size_z_shift = 0;
         cfg.workgroups_x_shift = 0;
         cfg.workgroups_y_shift = 0;
         cfg.workgroups_z_shift = 32;
         cfg.thread_group_split = MALI_SPLIT_MIN_EFFICIENT;
      }
   }

   /* Emit all sort of descriptors. */
#endif

   UNUSED struct pan_ptr tiler, vertex;

   if (idvs) {
#if PAN_ARCH == 9
      tiler = pan_pool_alloc_desc(&batch->pool.base, MALLOC_VERTEX_JOB);
#elif PAN_ARCH >= 6
      tiler = pan_pool_alloc_desc(&batch->pool.base, INDEXED_VERTEX_JOB);
#else
      UNREACHABLE("IDVS is unsupported on Midgard");
#endif
   } else {
      vertex = pan_pool_alloc_desc(&batch->pool.base, COMPUTE_JOB);
      tiler = pan_pool_alloc_desc(&batch->pool.base, TILER_JOB);
   }

   if ((!idvs && !vertex.cpu) || !tiler.cpu) {
      mesa_loge("jm_launch_draw failed");
      return;
   }

#if PAN_ARCH == 9
   assert(idvs && "Memory allocated IDVS required on Valhall");

   GENX(jm_emit_malloc_vertex_job)(batch, info, draw, secondary_shader,
                                   tiler.cpu);

   pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_MALLOC_VERTEX, false,
                  false, 0, 0, &tiler, false);
#else
   /* Fire off the draw itself */
   jm_emit_tiler_job(batch, info, draw, &invocation, secondary_shader,
                     tiler.cpu);
   if (idvs) {
#if PAN_ARCH >= 6
      jm_emit_vertex_draw(
         batch, pan_section_ptr(tiler.cpu, INDEXED_VERTEX_JOB, VERTEX_DRAW));

      pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_INDEXED_VERTEX,
                     false, false, 0, 0, &tiler, false);
#endif
   } else {
      jm_emit_vertex_job(batch, info, &invocation, vertex.cpu);
      jm_push_vertex_tiler_jobs(batch, &vertex, &tiler);
   }
#endif
}

/*
 * Indirect draws (v9)
 *
 * A MALLOC_VERTEX job takes the parameters of its draw from the job
 * descriptor, nowhere else. The CPU emits one job per draw, complete but for
 * those parameters, and a helper job (panlib_draw_indirect_array_helper in
 * src/panfrost/libpan/draw_helper.cl, one invocation per draw) reads the
 * commands and writes, in the job of each draw, the job type, the index or
 * vertex count, the base vertex, the instance count and the address of the
 * first index. A draw that has nothing to draw, or that is past the count of
 * pipe_draw_indirect_info::indirect_draw_count, becomes a Null job. The
 * helper writes the job type every time, the CPU only gives it a type for the
 * tiler chain to be right.
 *
 * Job chain of a range of draws:
 *
 *    COMPUTE         helper                          suppress prefetch
 *    MALLOC_VERTEX   draw 0         dep 1 = helper   suppress prefetch
 *    ...
 *    MALLOC_VERTEX   last draw      dep 1 = helper
 *
 * The code assumes that the job manager may fetch a job descriptor before
 * the jobs it depends on are done, and then runs the job as it was fetched.
 * Suppress prefetch on the helper and on every patched job but the last keeps
 * it from fetching any patched job before the helper is done, the dependency
 * keeps them from running before. Dependency slot 2 of the draws is the
 * tiler chain (pan_jc_add_job()).
 *
 * Nothing else depends on the parameters on v9: vertex attribute descriptors
 * don't (start_instance is not supported, the base instance of the commands
 * is ignored as it is for direct draws), and panfrost_draw_indirect() draws
 * on the CPU when the vertex shader reads draw parameters from its sysvals.
 */
void
GENX(jm_launch_draw_indirect)(struct panfrost_batch *batch,
                              const struct pipe_draw_info *info,
                              unsigned drawid_offset,
                              const struct pipe_draw_indirect_info *indirect,
                              unsigned first_draw, unsigned draw_count)
{
#if PAN_ARCH == 9
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *vs = ctx->prog[MESA_SHADER_VERTEX];
   struct panfrost_resource *cmds = pan_resource(indirect->buffer);
   struct panfrost_resource *count =
      indirect->indirect_draw_count ? pan_resource(indirect->indirect_draw_count)
                                    : NULL;
   const uint32_t job_stride = pan_size(MALLOC_VERTEX_JOB);

   assert(draw_count > 0);
   assert(!info->has_user_indices);
   assert(vs->info.vs.idvs && "Memory allocated IDVS required on Valhall");

   struct pan_ptr jobs =
      pan_pool_alloc_desc_array(&batch->pool.base, draw_count, MALLOC_VERTEX_JOB);
   if (!jobs.cpu) {
      mesa_loge("jm_launch_draw_indirect failed");
      return;
   }

   /* Every job starts as a copy of a direct draw of nothing. The template is
    * built in CPU memory: the pool is write-combined, reading the first job
    * back for each copy would be slow. The header is written when the job is
    * queued. */
   STATIC_ASSERT(pan_size(MALLOC_VERTEX_JOB) % sizeof(uint64_t) == 0);
   uint64_t tmpl[pan_size(MALLOC_VERTEX_JOB) / sizeof(uint64_t)] = {0};
   const struct pipe_draw_start_count_bias no_draw = {0};

   GENX(jm_emit_malloc_vertex_job)(batch, info, &no_draw,
                                   vs->info.vs.secondary_enable, tmpl);

   for (unsigned i = 0; i < draw_count; i++)
      memcpy((uint8_t *)jobs.cpu + ((size_t)i * job_stride), tmpl, job_stride);

   const unsigned index_size = info->index_size;
   const struct panlib_draw_indirect_array_helper_args args = {
      .jobs = jobs.gpu,
      .job_stride = job_stride,
      .jobs_per_draw = 1,

      .cmds = cmds->plane.base + indirect->offset +
              ((uint64_t)first_draw * indirect->stride),
      .cmd_stride = indirect->stride,
      .max_draw_count = first_draw + draw_count,
      .draw_count_addr =
         count ? count->plane.base + indirect->indirect_draw_count_offset : 0,
      .first_draw = first_draw,

      .index_size_log2 = index_size ? util_logbase2(index_size) : 0,
      .index_buffer =
         index_size ? pan_resource(info->index.resource)->plane.base : 0,
      .index_range_el =
         index_size ? info->index.resource->width0 / index_size : 0,

      /* Neither the sysvals nor the attribute descriptors depend on the draw
       * parameters, see above. */
      .first_vertex_offset = PANLIB_JM_NO_SYSVAL,
      .base_instance_offset = PANLIB_JM_NO_SYSVAL,
      .draw_id_offset = PANLIB_JM_NO_SYSVAL,

      /* Conditional rendering is decided on the CPU, before the draw call
       * gets here. */
      .pred_addr = 0,
   };

   /* The helper reads the commands and the draw count when it runs. A job of
    * this batch that writes them (transform feedback) is not ordered before
    * the helper by anything else, so make the helper wait for all the jobs
    * queued before it then. Writers in other batches have been flushed by
    * panfrost_batch_read_rsrc(). */
   enum panlib_barrier barrier = PANLIB_BARRIER_JM_SUPPRESS_PREFETCH;

   if (panfrost_any_batch_writes_rsrc(ctx, cmds) ||
       (count && panfrost_any_batch_writes_rsrc(ctx, count)))
      barrier |= PANLIB_BARRIER_JM_BARRIER;

   panlib_draw_indirect_array_helper_struct(batch, panlib_1d(draw_count),
                                            barrier, args, index_size != 0);

   const unsigned helper = batch->jm.jobs.vtc_jc.job_index;

   for (unsigned i = 0; i < draw_count; i++) {
      const struct pan_ptr job = {
         .cpu = (uint8_t *)jobs.cpu + ((size_t)i * job_stride),
         .gpu = jobs.gpu + ((uint64_t)i * job_stride),
      };

      pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_MALLOC_VERTEX,
                     false, i + 1 < draw_count, helper, 0, &job, false);
   }
#else
   UNREACHABLE("draw indirect not implemented for jm");
#endif
}

void
GENX(jm_launch_draw_fullscreen)(struct panfrost_batch *batch,
                                enum blitter_attrib_type type,
                                const struct blitter_attrib *attrib)
{
#if PAN_ARCH == 9
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct pan_ptr job, dcd, vertex_array;

   job = pan_pool_alloc_desc(&batch->pool.base, FULLSCREEN_JOB);
   if (!job.cpu) {
      mesa_loge("jm_launch_draw failed");
      return;
   }

   dcd = pan_pool_alloc_desc(&batch->pool.base, DRAW);
   if (!dcd.cpu) {
      mesa_loge("jm_launch_draw failed");
      return;
   }

   vertex_array = panfrost_emit_fullscreen_vertex_array(batch, type, attrib);
   jm_emit_tiler_draw(dcd.cpu, batch, true, u_reduced_prim(MESA_PRIM_QUADS),
                      &vertex_array);

   pan_section_pack(job.cpu, FULLSCREEN_JOB, PRIMITIVE, cfg) {
      cfg.scissor_array_enable = false;
   }
   pan_section_pack(job.cpu, FULLSCREEN_JOB, DCD, cfg) {
      cfg.address = dcd.gpu;
   }
   pan_section_pack(job.cpu, FULLSCREEN_JOB, TILER, cfg) {
      cfg.address = jm_emit_tiler_desc(batch);
   }
   memcpy(pan_section_ptr(job.cpu, FULLSCREEN_JOB, SCISSOR), &batch->scissor,
          pan_size(SCISSOR));

   pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_FULLSCREEN, false,
                  false, 0, 0, &job, false);
#else
   UNREACHABLE("draw fullscreen not available for arch < 9");
#endif
}

void
GENX(jm_emit_write_timestamp)(struct panfrost_batch *batch,
                              struct panfrost_resource *dst, unsigned offset)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct pan_ptr job = pan_pool_alloc_desc(&batch->pool.base, WRITE_VALUE_JOB);

   pan_section_pack(job.cpu, WRITE_VALUE_JOB, PAYLOAD, cfg) {
      cfg.address = dst->plane.base + offset;
      cfg.type = MALI_WRITE_VALUE_TYPE_SYSTEM_TIMESTAMP;
   }

   pan_jc_add_job(&batch->jm.jobs.vtc_jc, MALI_JOB_TYPE_WRITE_VALUE, false,
                  false, 0, 0, &job, false);
   panfrost_batch_write_rsrc(batch, dst);
}

int
GENX(jm_init_context)(struct panfrost_context *ctx)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct panfrost_device *dev = pan_device(ctx->base.screen);

   util_dynarray_init(&ctx->jm.reset.fences, NULL);
   ctx->jm.reset.status = PIPE_NO_RESET;
   ctx->base.get_device_reset_status = jm_get_device_reset_status;

   /* A job timeout cancels the jobs of a JM context, which tells a context
    * that it lost work only if no other context submits through the same JM
    * context, so a context with reset notification gets one of its own
    * (panfrost 1.5).
    */
   bool reset_notification =
      (ctx->flags & PIPE_CONTEXT_LOSE_CONTEXT_ON_RESET) &&
      pan_kmod_driver_version_at_least(&dev->kmod.dev->driver, 1, 5);
   bool priority =
      ctx->flags & (PIPE_CONTEXT_HIGH_PRIORITY | PIPE_CONTEXT_LOW_PRIORITY);

   ctx->jm.handle = 0;

   /* The default context is medium prio, so we use that one. */
   if (!reset_notification && !priority)
      return 0;

   enum drm_panfrost_jm_ctx_priority prio;

   if (ctx->flags & PIPE_CONTEXT_HIGH_PRIORITY)
      prio = PANFROST_JM_CTX_PRIORITY_HIGH;
   else if (ctx->flags & PIPE_CONTEXT_LOW_PRIORITY)
      prio = PANFROST_JM_CTX_PRIORITY_LOW;
   else
      prio = PANFROST_JM_CTX_PRIORITY_MEDIUM;

   struct drm_panfrost_jm_ctx_create args = {
      .priority = prio,
   };

   int ret = pan_kmod_ioctl(panfrost_device_fd(dev),
                            DRM_IOCTL_PANFROST_JM_CTX_CREATE,
                            &args);

   /* The kernel limits the number of JM contexts of a file. A context of
    * the default priority then shares the default JM context, and can only
    * report resets of unknown cause.
    */
   if (ret && priority)
      return -1;

   if (!ret)
      ctx->jm.handle = args.handle;

   if (reset_notification) {
      if (pan_kmod_sync_create(dev->kmod.dev, 0, &ctx->jm.reset.syncobj))
         return -1;

      ctx->jm.reset.enabled = true;
      ctx->jm.reset.own_jm_ctx = ctx->jm.handle != 0;
   }

   return 0;
}

void
GENX(jm_cleanup_context)(struct panfrost_context *ctx)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_JM);

   struct panfrost_device *dev = pan_device(ctx->base.screen);

   /* Destroying a JM context stops the jobs still running in it. The work of
    * a context with reset notification may outlive the context (a shared
    * texture, an EGLImage, an exported buffer), so let its pending jobs
    * finish first, as is done for the default JM context below.
    */
   jm_check_job_fences(ctx, true);
   util_dynarray_foreach(&ctx->jm.reset.fences, int, fd) {
      sync_wait(*fd, -1);
      close(*fd);
   }
   util_dynarray_fini(&ctx->jm.reset.fences);

   if (ctx->jm.reset.enabled && ctx->jm.handle) {
      drmSyncobjWait(panfrost_device_fd(dev), &ctx->syncobj, 1, INT64_MAX, 0,
                     NULL);
   }

   if (ctx->jm.reset.syncobj)
      pan_kmod_sync_destroy(dev->kmod.dev, ctx->jm.reset.syncobj);

   ctx->jm.reset.syncobj = 0;
   ctx->jm.reset.enabled = false;
   ctx->jm.reset.own_jm_ctx = false;

   if (!ctx->jm.handle) {
      /* Without an explicit JM context, nothing kills the jobs this context
       * still has in flight, and they point at memory that is in no job's BO
       * list -- the screen-wide shader and descriptor pools -- so nothing in
       * the kernel keeps it alive either. An application that tears down
       * without a glFinish() would have it released under the GPU, and every
       * job still queued would fault and hit the scheduler timeout. The
       * context syncobj is the out-fence of the last job submitted.
       */
      drmSyncobjWait(panfrost_device_fd(dev), &ctx->syncobj, 1, INT64_MAX, 0,
                     NULL);
      return;
   }

   struct drm_panfrost_jm_ctx_destroy args = {
      .handle = ctx->jm.handle,
   };

   ASSERTED int ret = pan_kmod_ioctl(panfrost_device_fd(dev),
                                     DRM_IOCTL_PANFROST_JM_CTX_DESTROY,
                                     &args);

   assert(!ret);
}
