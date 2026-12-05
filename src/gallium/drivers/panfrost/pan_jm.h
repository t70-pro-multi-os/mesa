/*
 * Copyright (C) 2023 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef __PAN_JM_H__
#define __PAN_JM_H__

#include "pan_jc.h"

#include "pipe/p_defines.h"
#include "util/u_dynarray.h"

struct panfrost_jm_context {
   uint32_t handle;

   /* Reset notification of a context created with
    * PIPE_CONTEXT_LOSE_CONTEXT_ON_RESET. The kernel puts the error of a job
    * that faulted, or that was cancelled after a timeout, on its fence, so
    * the fence of every job the context submits is watched until it is
    * signalled.
    */
   struct {
      bool enabled;

      /* The context submits through a JM context of its own, so the jobs
       * cancelled after a timeout are its own.
       */
      bool own_jm_ctx;

      /* Sync files of the jobs whose fence was not seen signalled. */
      struct util_dynarray fences;

      /* Out-fence of the vertex/tiler chains of a batch with a fragment
       * job, which need none otherwise.
       */
      uint32_t syncobj;

      enum pipe_reset_status status;
   } reset;
};

struct panfrost_jm_batch {
   /* Job related fields. */
   struct {
      /* Vertex/tiler/compute job chain. */
      struct pan_jc vtc_jc;

      /* Fragment job, only one per batch. */
      uint64_t frag;
   } jobs;

   /* Index of the job that the first job of a chain of compute jobs waits
    * for (see pan_jm_poly.c): the last transform feedback or compute job,
    * which is queued with the barrier bit and so waits for every job before
    * it, or the last compute job of a geometry shader chain, whichever came
    * last. Zero if there is none. */
   unsigned last_compute_job;

   /* Layered rendering (v9, see jm_emit_layered_fbds()). Each layer of the
    * framebuffer has a tiler context, a framebuffer descriptor and a
    * fragment job of its own. */
   struct {
      /* Layers of the framebuffer, one if it isn't layered
       * (panfrost_fb_layer_count()). */
      unsigned count;

      /* Layer whose tiler context the draws being queued go to, and the
       * value of the layer_id sysval. Draws whose vertex stage writes
       * gl_Layer are queued once per layer (pan_jm_poly.c), the others go
       * to the first layer. */
      unsigned current;

      /* Framebuffer descriptors of the layers, stride bytes apart. All of
       * them have the same layout, so the same tag. */
      uint64_t fbds;
      uint64_t fbd_tag;
      unsigned fbd_stride;
   } layers;
};

#if defined(PAN_ARCH) && PAN_ARCH < 10

#include "genxml/gen_macros.h"
#include "util/u_blitter.h"

struct panfrost_batch;
struct panfrost_context;
struct panfrost_resource;
struct pan_fb_info;
struct pan_tls_info;
struct pipe_draw_info;
struct pipe_grid_info;
struct pipe_draw_start_count_bias;

int GENX(jm_init_context)(struct panfrost_context *ctx);

void GENX(jm_cleanup_context)(struct panfrost_context *ctx);

int
GENX(jm_init_batch)(struct panfrost_batch *batch);

static inline void
GENX(jm_cleanup_batch)(struct panfrost_batch *batch)
{
}

int GENX(jm_submit_batch)(struct panfrost_batch *batch);

static inline void
GENX(jm_prepare_tiler)(struct panfrost_batch *batch, struct pan_fb_info *fb)
{
}

void GENX(jm_preload_fb)(struct panfrost_batch *batch, struct pan_fb_info *fb);
void GENX(jm_emit_fbds)(struct panfrost_batch *batch, struct pan_fb_info *fb,
                        struct pan_tls_info *tls);
void GENX(jm_emit_fragment_job)(struct panfrost_batch *batch,
                                const struct pan_fb_info *pfb);

void GENX(jm_launch_xfb)(struct panfrost_batch *batch,
                         const struct pipe_draw_info *info, unsigned count);

void GENX(jm_launch_grid)(struct panfrost_batch *batch,
                          const struct pipe_grid_info *info);

void GENX(jm_launch_draw)(struct panfrost_batch *batch,
                          const struct pipe_draw_info *info,
                          unsigned drawid_offset,
                          const struct pipe_draw_start_count_bias *draw,
                          unsigned vertex_count);
void GENX(jm_launch_draw_indirect)(struct panfrost_batch *batch,
                                   const struct pipe_draw_info *info,
                                   unsigned drawid_offset,
                                   const struct pipe_draw_indirect_info *indirect,
                                   unsigned first_draw, unsigned draw_count);
void GENX(jm_launch_draw_fullscreen)(struct panfrost_batch *batch,
                                     enum blitter_attrib_type type,
                                     const struct blitter_attrib *attrib);

void GENX(jm_emit_write_timestamp)(struct panfrost_batch *batch,
                                   struct panfrost_resource *dst,
                                   unsigned offset);

#if PAN_ARCH == 9
void GENX(jm_emit_malloc_vertex_job)(struct panfrost_batch *batch,
                                     const struct pipe_draw_info *info,
                                     const struct pipe_draw_start_count_bias *draw,
                                     bool secondary_shader, void *job);

struct panfrost_poly_draw;

bool GENX(jm_poly_prepare)(struct panfrost_batch *batch,
                           const struct pipe_draw_info *info,
                           const struct pipe_draw_start_count_bias *draw,
                           struct panfrost_poly_draw *pd);

bool GENX(jm_poly_prepare_xfb)(struct panfrost_batch *batch,
                               const struct pipe_draw_info *info,
                               const struct pipe_draw_start_count_bias *draw,
                               struct panfrost_poly_draw *pd);

void GENX(jm_poly_launch)(struct panfrost_batch *batch,
                          struct panfrost_poly_draw *pd, bool rasterize);

struct panfrost_tess_draw;

bool GENX(jm_tess_prepare)(struct panfrost_batch *batch,
                           const struct pipe_draw_info *info,
                           const struct pipe_draw_start_count_bias *draw,
                           struct panfrost_tess_draw *td);

void GENX(jm_tess_launch)(struct panfrost_batch *batch,
                          struct panfrost_tess_draw *td, bool rasterize);
#endif

#endif /* PAN_ARCH < 10 */

#endif
