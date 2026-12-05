/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_BUFFER_H
#define PANVK_CMD_BUFFER_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdint.h>

#include "vulkan/runtime/vk_command_buffer.h"

#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_dispatch.h"
#include "panvk_cmd_draw.h"
#include "panvk_cmd_push_constant.h"
#include "panvk_descriptor_set.h"
#include "panvk_descriptor_set_layout.h"
#include "panvk_device.h"
#include "panvk_macros.h"
#include "panvk_mempool.h"
#include "panvk_shader.h"

#include "pan_jc.h"

#include "util/list.h"

#include "genxml/gen_macros.h"

/* When a write that was put off until the batch has run takes place, see
 * panvk_per_arch(cmd_defer_write_value)(). */
enum panvk_jm_deferred_write_phase {
   /* Results: the reports of a query, a timestamp. */
   PANVK_JM_DEFERRED_WRITE_RESULT,

   /* What tells the CPU that results can be read: the availability of a
    * query. Written by a job chain that starts after the one that wrote the
    * results has ended. */
   PANVK_JM_DEFERRED_WRITE_AVAILABILITY,

   PANVK_JM_DEFERRED_WRITE_PHASE_COUNT,
};

struct panvk_jm_deferred_write {
   enum panvk_jm_deferred_write_phase phase;
   enum mali_write_value_type type;
   uint64_t addr;
   uint64_t value;
};

struct panlib_jm_predicate_table;

struct panvk_batch {
   struct list_head node;
   struct util_dynarray jobs;
   struct util_dynarray event_ops;
   struct pan_jc vtc_jc;
   struct pan_jc frag_jc;

   /* struct panvk_jm_deferred_write entries: memory writes to do once all
    * the jobs of this batch have run, fragment jobs included. Emptied when
    * the batch is closed, see panvk_per_arch(cmd_defer_write_value)(). */
   struct util_dynarray deferred_writes;

   /* A job of the vertex/tiler/compute chain reads the system timestamp of
    * the GPU: the kernel is asked to keep the counters running while the
    * chain is on the hardware (PANFROST_JD_REQ_CYCLE_COUNT). Set by
    * panvk_jm_add_write_value_job(). */
   bool needs_cycle_count;

   /* Index of the first job of the run of Suppress Prefetch jobs the
    * vertex/tiler/compute chain currently ends with, zero if the last job
    * doesn't have the bit. Maintained by panvk_jm_add_job() to check that
    * GPU-patched jobs are queued the right way, see panvk_cmd_jobs.h. */
   unsigned no_prefetch_from;

   /* The command buffer the batch belongs to. */
   struct panvk_cmd_buffer *cmdbuf;

   /* The last cache flush job the jm_flush debug switch queued, the jobs it
    * waits for and whether it flushes the tiler caches; job is zero if the
    * next job can't share it. See panvk_cmd_jobs.h. */
   struct {
      unsigned dep1, dep2, job;
      bool tiler;
   } debug_flush;

   /* Index of the job of the last pipeline barrier that was recorded in the
    * batch instead of ending it, zero if there is none. Every job queued
    * after it waits for it, see rule 7 of panvk_cmd_jobs.h. */
   unsigned barrier_job;

   struct {
      struct pan_ptr desc;
      uint32_t desc_stride;
      uint32_t bo_count;

      /* One slot per color, two more slots for the depth/stencil buffers. */
      struct pan_kmod_bo *bos[MAX_RTS + 2];
      uint32_t layer_count;

      /* Each framebuffer descriptor has room for a ZS/CRC extension. */
      bool has_zs_crc_ext;
   } fb;
   struct {
      struct pan_kmod_bo *src, *dst;
   } blit;
   struct pan_ptr tls;
   struct {
      struct pan_tiler_context ctx;
      struct pan_ptr heap_desc;
      struct pan_ptr ctx_descs;
      struct mali_tiler_heap_packed heap_templ;
      struct mali_tiler_context_packed ctx_templ;
   } tiler;
   struct pan_tls_info tlsinfo;
   unsigned wls_total_size;
   bool issued;

   /* The BOs of the pools of the command buffer when the batch was closed.
    * They hold all the memory the jobs of the batch can use: pools only
    * grow until the command buffer is reset. */
   struct {
      struct panvk_pool_mark desc, varying, tls;
   } pool_bos;

#if PAN_ARCH >= 9
   /* Geometry shader emulation, see jm/panvk_cmd_poly.h. */
   struct {
      /* Index of the last job the last poly chain queued in front of its
       * draw, zero if the batch has none. The next chain waits for it. */
      unsigned last_job;

      /* The poly heap was reset by a job of this batch, and how many draws
       * took memory from it since. */
      bool heap_ready;
      uint32_t heap_draws;

      /* What is in the heap was left by a tessellated draw, which can take
       * any share of it: the next draw that uses the heap resets it, see
       * jm/panvk_cmd_tess.h. */
      bool heap_tess;
   } poly;

   /* The table of predicated jobs that is being filled, see
    * panvk_jm_add_predicated_job() in panvk_cmd_jobs.h. */
   struct {
      /* Index of the job that walks the table, zero while the batch has no
       * table. */
      unsigned patcher;

      /* Index of the job the patcher waits for, zero for none. */
      unsigned dep;

      /* Index of the last job of the table, the patcher if it is empty. The
       * table only takes another job while this is the last job of the
       * chain. */
      unsigned last_job;

      /* The predicate the patcher was given. */
      uint64_t pred_addr;
      uint32_t pred_inverted;

      /* The table, how many jobs it has room for, and how many it holds. */
      struct panlib_jm_predicate_table *table;
      uint32_t capacity;
      uint32_t job_count;
   } cond_render;

   /* The batch has draws that aren't vk_meta's, which depend on the
    * provoking vertex mode of its tiler contexts. */
   bool has_app_draws;
#endif
};

enum panvk_cmd_event_op_type {
   PANVK_EVENT_OP_SET,
   PANVK_EVENT_OP_RESET,
   PANVK_EVENT_OP_WAIT,
};

struct panvk_cmd_event_op {
   enum panvk_cmd_event_op_type type;
   struct panvk_event *event;
};

#if PAN_ARCH == 9
/* Descriptors of the Valhall draw path that outlive the draw they were built
 * for, see jm/panvk_vX_cmd_draw_valhall.c. Each one is rebuilt when something
 * it is made from changed, and reused by the draws in between. They live in
 * the descriptor pool of the command buffer, like everything a batch points
 * to, so a batch that ends doesn't invalidate them. */
struct panvk_jm_draw_descs {
   /* Blend descriptors, one per render target (a render pass has at least
    * one, see cmd_init_render_state()), and the depth/stencil descriptor.
    * Zero until the first ones are built. */
   uint64_t blend;
   uint32_t blend_count;
   uint64_t zsd;

   /* The fragment shader they were built for: what get_fs() returned, NULL
    * if the draw had no use for one. */
   const struct panvk_shader_variant *blend_fs;
   const struct panvk_shader_variant *zsd_fs;

   /* The DCD, without the shader environments of the vertex stage. Most of
    * what a DCD is packed from has no dirty bit: addresses (the local storage
    * of the batch, the descriptors above, the resource table and FAUs of the
    * fragment shader), the primitive type of the draw, the depth range. That
    * part is the key, and the DCD is repacked when the key differs. */
   struct {
      struct mali_draw_packed desc;
      bool valid;

      struct panvk_jm_dcd_key {
         uint64_t tls;
         uint64_t blend;
         uint64_t zsd;
         uint64_t occlusion;
         uint64_t fs_res_table;
         uint64_t fs_spd;
         uint64_t fs_fau;
         uint32_t blend_count;
         uint32_t fs_fau_count;
         uint32_t occlusion_mode;
         VkImageAspectFlags rasterization_order_access;
         enum mesa_prim reduced_prim;
         float min_z;
         float max_z;
         /* The fragment shader clips the primitives of the hardware vertex
          * stage, see jm/panvk_clip_distance.h. */
         bool fs_clips;
         uint32_t tess_flips_front_face;
      } key;
   } dcd;
};
#endif

struct panvk_cmd_buffer {
   struct vk_command_buffer vk;

   struct panvk_pool desc_pool;
   struct panvk_pool varying_pool;
   struct panvk_pool tls_pool;
   struct list_head batches;
   struct list_head push_sets;
   struct panvk_batch *cur_batch;

   struct {
      struct panvk_cmd_graphics_state gfx;
      struct panvk_cmd_compute_state compute;
      struct panvk_push_constant_state push_constants;
      uint64_t descriptor_buffers[MAX_SETS];
      bool uses_poly_heap;

#if PAN_ARCH == 9
      /* Counters of the active queries, see panvk_cmd_query.h. Graphics and
       * compute alike: a pipeline statistics query counts both. */
      struct panvk_jm_query_state queries;

      struct panvk_jm_draw_descs draw_descs;

      /* VK_EXT_conditional_rendering. While enabled, the draws and
       * dispatches that are recorded only run if the 32-bit value at addr is
       * non-zero, or zero if inverted, when the GPU gets to them. See
       * panvk_jm_cmd_predicate() in panvk_cmd_jobs.h. */
      struct {
         bool enabled;
         bool inverted;
         uint64_t addr;
      } cond_render;

      /* VK_EXT_transform_feedback, see jm/panvk_vX_cmd_xfb.c. */
      struct {
         /* The bound buffers: device address and size of each range, zero
          * if nothing is bound. */
         struct {
            uint64_t dev_addr;
            uint64_t size;
         } bufs[POLY_MAX_SO_BUFFERS];

         /* Between vkCmdBeginTransformFeedbackEXT() and
          * vkCmdEndTransformFeedbackEXT(). */
         bool active;

         /* While active: device address of POLY_MAX_SO_BUFFERS 32-bit
          * words, the number of bytes captured in each buffer so far. The
          * jobs of the draws advance them. */
         uint64_t offsets;
      } xfb;
#endif
   } state;
};

VK_DEFINE_HANDLE_CASTS(panvk_cmd_buffer, vk.base, VkCommandBuffer,
                       VK_OBJECT_TYPE_COMMAND_BUFFER)

#define panvk_cmd_buffer_obj_list_init(cmdbuf, list_name)                      \
   list_inithead(&(cmdbuf)->list_name)

#define panvk_cmd_buffer_obj_list_cleanup(cmdbuf, list_name)                   \
   do {                                                                        \
      struct panvk_cmd_pool *__pool =                                          \
         container_of(cmdbuf->vk.pool, struct panvk_cmd_pool, vk);             \
      list_splicetail(&(cmdbuf)->list_name, &__pool->list_name);               \
   } while (0)

#define panvk_cmd_buffer_obj_list_reset(cmdbuf, list_name)                     \
   do {                                                                        \
      struct panvk_cmd_pool *__pool =                                          \
         container_of(cmdbuf->vk.pool, struct panvk_cmd_pool, vk);             \
      list_splicetail(&(cmdbuf)->list_name, &__pool->list_name);               \
      list_inithead(&(cmdbuf)->list_name);                                     \
   } while (0)

static inline struct panvk_descriptor_state *
panvk_cmd_get_desc_state(struct panvk_cmd_buffer *cmdbuf,
                         VkPipelineBindPoint bindpoint)
{
   switch (bindpoint) {
   case VK_PIPELINE_BIND_POINT_GRAPHICS:
      return &cmdbuf->state.gfx.desc_state;

   case VK_PIPELINE_BIND_POINT_COMPUTE:
      return &cmdbuf->state.compute.desc_state;

   default:
      assert(!"Unsupported bind point");
      return NULL;
   }
}

extern const struct vk_command_buffer_ops panvk_per_arch(cmd_buffer_ops);

struct panvk_batch *
   panvk_per_arch(cmd_open_batch)(struct panvk_cmd_buffer *cmdbuf);

void panvk_per_arch(cmd_close_batch)(struct panvk_cmd_buffer *cmdbuf);

/* Have the job manager store a value in memory once the current batch is
 * done: after all its jobs, the fragment jobs included, and after the GPU
 * caches were flushed behind them. There must be a current batch.
 *
 * The writes are WRITE_VALUE jobs in a batch of their own (two if both
 * phases are used, see enum panvk_jm_deferred_write_phase) that is queued
 * right behind this one when it gets closed, whatever closes it. Nothing
 * here closes the batch, which is the point: closing a batch in the middle
 * of a render pass writes the framebuffer out and reads it back.
 *
 * What it is for: things whose value or meaning depends on work that only
 * completes when the batch ends, like the availability of a query that
 * ends inside a render pass, or a timestamp taken there. */
void panvk_per_arch(cmd_defer_write_value)(
   struct panvk_cmd_buffer *cmdbuf, enum panvk_jm_deferred_write_phase phase,
   enum mali_write_value_type type, uint64_t addr, uint64_t value);

/* Where the parts of a framebuffer descriptor that starts at cpu go: the
 * ZS/CRC extension, if the descriptor has one, comes right after the
 * descriptor, then the render targets. */
static inline struct pan_fb_descs
panvk_jm_fb_descs(void *cpu, bool has_zs_crc_ext)
{
   uint8_t *ext = (uint8_t *)cpu + pan_size(FRAMEBUFFER);

   return (struct pan_fb_descs){
      .fbd = cpu,
      .zs_crc = has_zs_crc_ext ? (void *)ext : NULL,
      .rts = (void *)(ext + (has_zs_crc_ext ? pan_size(ZS_CRC_EXTENSION) : 0)),
   };
}

#if PAN_ARCH == 9
/* CRCs of color attachments (transaction elimination), see
 * jm/panvk_vX_cmd_crc.c. */

/* Whether a color attachment of the current render pass may get CRCs: its
 * framebuffer descriptors then need room for a ZS/CRC extension. */
bool panvk_per_arch(jm_crc_may_be_used)(const struct panvk_cmd_buffer *cmdbuf);

/* Called when the current batch is closed, once the framebuffer descriptors
 * of its layer_count layers and their fragment jobs are emitted. fbd_info
 * describes the last one, frag_job is its fragment job. Writes for after the
 * batch are added to deferred_writes, a dynarray of
 * struct panvk_jm_deferred_write. */
void panvk_per_arch(jm_crc_prepare_fragment)(
   struct panvk_cmd_buffer *cmdbuf, const struct pan_fb_desc_info *fbd_info,
   uint32_t layer_count, struct pan_ptr frag_job,
   struct util_dynarray *deferred_writes);

/* The CRCs whose header is at crc_header_addr no longer match the image,
 * for everything recorded after this. */
void panvk_per_arch(jm_crc_invalidate)(struct panvk_cmd_buffer *cmdbuf,
                                       uint64_t crc_header_addr);

/* The same for the images of a barrier that need it. */
void panvk_per_arch(jm_crc_invalidate_for_barriers)(
   struct panvk_cmd_buffer *cmdbuf, const VkDependencyInfo *info);

/* The same for the attachments of a render pass whose layout transition from
 * VK_IMAGE_LAYOUT_PREINITIALIZED or VK_IMAGE_LAYOUT_UNDEFINED the render pass
 * lowering folded into vkCmdBeginRendering(). */
void panvk_per_arch(jm_crc_invalidate_for_rendering)(
   struct panvk_cmd_buffer *cmdbuf, const VkRenderingInfo *info);
#endif

#if PAN_ARCH == 9
/* Add numbers that are in GPU memory to a counter of an active query
 * (panvk_cmd_query.h): value_count 32-bit values that are value_stride bytes
 * apart, starting at values. Their sum times multiplier is added to the GPU
 * report of the counter:
 *
 *    counter += multiplier * (values[0] + values[1] + ...)
 *
 * This is for what only the GPU knows when the command is recorded: counts
 * an earlier job of the batch leaves in memory, fields of an indirect
 * command. What the CPU knows goes through panvk_query_counter_add(), for
 * free.
 *
 * Queues one compute job in the current batch, which there must be, and
 * which the caller made room in (panvk_jm_reserve_jobs(), rule 1 of
 * panvk_cmd_jobs.h). The job waits for everything queued before it, the
 * writers of values among them, and what adds to the same counter after it
 * must wait for it the same way: it reads the report, adds and writes it
 * back. Does nothing if the counter is not counting. */
void panvk_per_arch(jm_query_counter_add_gpu)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_query_counter *counter,
   uint64_t values, uint32_t value_stride, uint32_t value_count,
   uint32_t multiplier);

/* Add the compute shader invocations of a dispatch of cs to the pipeline
 * statistics query that counts them, if any. Call it once the batch of the
 * dispatch is open and before anything the dispatch patches is queued: an
 * indirect dispatch is counted by a job of that batch. */
void panvk_per_arch(jm_query_count_dispatch)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *cs,
   const struct panvk_dispatch_info *info);

/* Add what a draw of the application assembles and shades to the pipeline
 * statistics query that counts it, if any: info is the draw as described in
 * struct panvk_jm_draw, first_draw the index of its first draw in the draw
 * call if it is an array of indirect draws. Call it before the jobs of the
 * draw are prepared: what can't be counted on the CPU is counted by a job
 * queued in the current batch. */
void panvk_per_arch(jm_query_count_draw)(struct panvk_cmd_buffer *cmdbuf,
                                         const struct panvk_draw_info *info,
                                         uint32_t first_draw);
#endif

VkResult panvk_per_arch(cmd_alloc_fb_desc)(struct panvk_cmd_buffer *cmdbuf);

VkResult panvk_per_arch(cmd_alloc_tls_desc)(struct panvk_cmd_buffer *cmdbuf,
                                            bool gfx);

VkResult
   panvk_per_arch(cmd_prepare_tiler_context)(struct panvk_cmd_buffer *cmdbuf,
                                             uint32_t layer_idx);

void panvk_per_arch(cmd_bind_shaders)(struct vk_command_buffer *vk_cmd,
                                      uint32_t stage_count,
                                      const mesa_shader_stage *stages,
                                      struct vk_shader **const shaders);

#if PAN_ARCH >= 9
/* A draw on the Valhall JM draw path, jm/panvk_vX_cmd_draw_valhall.c.
 *
 *    struct panvk_jm_draw draw = {.info = {...}};
 *
 *    if (!panvk_per_arch(jm_draw_prepare)(cmdbuf, &draw))
 *       return;
 *    if (panvk_per_arch(jm_draw_emit)(cmdbuf, &draw) != VK_SUCCESS)
 *       return;
 *    panvk_per_arch(jm_draw_finish)(cmdbuf, &draw);
 *
 * Nothing that closes the batch may happen between prepare and finish:
 * cmdbuf->cur_batch stays the same. Jobs the caller queues itself in
 * between, with panvk_jm_add_job() or a precompiled kernel, must be announced
 * in extra_jobs.
 *
 * The one exception is the jm_split debug switch (panvk_cmd_jobs.h). For an
 * indirect draw of the application with api_info and extra_jobs left at
 * zero, jm_draw_emit() ends the batch after the helper and queues the draw
 * jobs on a new one, for which it makes the framebuffer descriptor, tls and
 * dcd again. Read cmdbuf->cur_batch again after jm_draw_emit().
 */
struct panvk_jm_draw {
   /* Draw parameters, set by the caller.
    *
    * Indirect draws (info.indirect.buffer_dev_addr != 0) are arrays of
    * info.indirect.draw_count draws whose commands
    * (VkDraw[Indexed]IndirectCommand, or a struct poly_indirect_draw
    * written by an earlier job of the batch) are info.indirect.stride bytes
    * apart. The counts, offsets and the base instance come from the GPU: set
    * vertex.count and instance.count to 1 and leave the rest at zero. For
    * indexed ones, info.index gives the index buffer (address, size, index
    * size, restart) and index.offset must be zero. Both
    * info.indirect.count_buffer_dev_addr and the predicate of the command
    * buffer are honoured.
    *
    * An array can't hold more than panvk_jm_draws_per_helper(jobs per draw)
    * draws, where a draw has a job per layer and viewport. Bigger draw calls
    * must be cut in several arrays, each with its own jm_draw_prepare(),
    * using first_draw below. */
   struct panvk_draw_info info;

   /* For indirect draws, index of the first draw of the array in its draw
    * call: draw i of the array has gl_DrawID first_draw + i, and that is
    * what is compared with the count buffer. */
   uint32_t first_draw;

   /* Index of the job of the current batch that the draw has to wait for,
    * zero if none. For indirect draws whose commands (or count) are written
    * by a job of the batch, that job: the helper then depends on it. The
    * indirect draws of the API leave it at zero, their commands come from
    * outside the batch. Despite its name, direct draws honour it too: each of
    * their MALLOC_VERTEX jobs then depends on that job (slot 1), which is
    * for draws that fetch vertex data or indices an earlier job of the batch
    * writes. Read by jm_draw_emit(), so it can be set after
    * jm_draw_prepare(), once the job is queued. */
   uint32_t indirect_dep;

   /* For callers that queue such a job before jm_draw_prepare(), which may
    * start a new batch: the job and the batch it is in. The draw path of the
    * application's draws turns it into indirect_dep if the draw stays in
    * that batch (the batches of a command buffer run one after the other).
    * NULL if there is no such job. */
   const struct panvk_batch *dep_batch;
   unsigned dep;

   /* Set when info is not the draw of the application but one that was
    * generated for the rasterizer, by geometry shader emulation
    * (jm/panvk_cmd_poly.h): the draw the application asked for. It is what
    * the API vertex shader, which is not the hardware vertex stage then,
    * goes by: its vertex attributes (base instance), the draw parameter
    * sysvals, and whether those are written by the GPU because the draw is
    * indirect. NULL for an ordinary draw, where info is both. */
   const struct panvk_draw_info *api_info;

   /* How many times jm_draw_emit() will be called before jm_draw_finish(),
    * zero meaning once, and how many jobs the caller queues itself. Both are
    * only used to reserve job indices in jm_draw_prepare(), which also
    * reserves one predicate patcher for each of those jobs while conditional
    * rendering is enabled (panvk_jm_add_predicated_job() in
    * jm/panvk_cmd_jobs.h): extra_jobs doesn't count the patchers. */
   uint32_t max_emits;
   uint32_t extra_jobs;

   /* Everything below is filled by jm_draw_prepare(). */

   /* Rasterization is discarded: the framebuffer, blend, depth/stencil and
    * DCD parts of the state below are not prepared, and jm_draw_emit()
    * queues nothing. The draw is still worth preparing if something gives
    * it an effect of its own, see jm_draw_has_pre_raster_effects(). */
   bool skip_raster;

   /* Shader of the hardware vertex stage (see get_hw_vs()) and fragment
    * shader, NULL if the draw doesn't need one. */
   const struct panvk_shader_variant *hw_vs;
   const struct panvk_shader_variant *fs;

   /* The draw is replayed on layer_count layers: the views of view_mask
    * with multiview, layers 0 to layer_count - 1 otherwise. */
   uint32_t view_mask;
   uint32_t layer_count;
   bool hw_vs_uses_layer_id;

   /* And on viewports 0 to viewports.count - 1 if the hardware vertex stage
    * writes gl_ViewportIndex, on viewport 0 only otherwise (count = 1). A
    * draw has one job per viewport and layer. fs_reads_id is set when the
    * fragment shader reads gl_ViewportIndex: each viewport then gets
    * fragment shader FAUs of its own. */
   struct {
      uint32_t count;
      bool fs_reads_id;
   } viewports;

   /* Descriptors shared by all the layers of the draw. The DCD is complete
    * but for the shader environments of the vertex stage, which live in the
    * job, and is that of viewport 0. Only the TLS is valid with
    * skip_raster. */
   uint64_t tls;
   uint64_t blend;
   uint32_t blend_count;
   uint64_t zsd;
   struct mali_draw_packed dcd;

   /* Table of struct panlib_jm_instance_attrib for the indirect draw
    * helper, zero if the GPU has no attribute descriptor to patch. */
   uint64_t instance_attribs;

   /* jm_draw_emit() bookkeeping. */
   uint32_t emitted;
   bool vs_desc_patched;
};

/* Prepare everything that doesn't depend on the vertex/index range of the
 * draw. Returns false if there is nothing to emit, either because the draw
 * can't have any effect or because an allocation failed (the error is
 * recorded on the command buffer). Don't call the other stages then.
 *
 * May start a new batch: read cmdbuf->cur_batch after this call. */
bool panvk_per_arch(jm_draw_prepare)(struct panvk_cmd_buffer *cmdbuf,
                                     struct panvk_jm_draw *draw);

/* Queue the jobs of the draw on the current batch: a MALLOC_VERTEX job on
 * each layer and viewport and, for an array of indirect draws, one helper
 * followed by a MALLOC_VERTEX job per draw, layer and viewport that it
 * patches.
 *
 * Can be called up to max_emits times for one jm_draw_prepare(), with
 * different info.vertex, info.instance.count, info.index,
 * info.indirect.buffer_dev_addr, info.indirect.count_buffer_dev_addr and
 * first_draw each time. info.indirect.draw_count may change too but must not
 * exceed what it was in jm_draw_prepare(). info.prim, info.instance.base and
 * whether the draw is indirect must not change. */
VkResult panvk_per_arch(jm_draw_emit)(struct panvk_cmd_buffer *cmdbuf,
                                      struct panvk_jm_draw *draw);

/* Dirty state tracking, once the jobs of the draw are queued. */
void panvk_per_arch(jm_draw_finish)(struct panvk_cmd_buffer *cmdbuf,
                                    const struct panvk_jm_draw *draw);
#endif

/* If a job was added to reset the heap, it's job id is returned in 'job_id'
 * so that it can be used in dependencies */
VkResult panvk_per_arch(cmd_init_poly_heap)(struct panvk_cmd_buffer *cmdbuf,
                                            unsigned *job_id);

#endif
