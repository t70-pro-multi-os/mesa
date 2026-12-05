/*
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_device.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "genxml/gen_macros.h"

#include "decode.h"

#include "panvk_cmd_buffer.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_event.h"
#include "panvk_image.h"
#include "panvk_image_view.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"
#include "panvk_priv_bo.h"
#include "panvk_queue.h"

#include "vk_drm_syncobj.h"
#include "vk_framebuffer.h"

#include "kmod/pan_kmod.h"

#include "util/libsync.h"

#include <errno.h>
#include <string.h>

#include "drm-uapi/panfrost_drm.h"

/* Submits the job chains of a batch and sets *queued when at least one was
 * submitted. A submission the kernel refuses loses the queue: everything
 * queued after it would wait for a fence that never signals. */
static VkResult
panvk_queue_submit_batch(struct panvk_gpu_queue *queue,
                         struct panvk_cmd_buffer *cmdbuf,
                         struct panvk_batch *batch, uint32_t *bos,
                         unsigned nr_bos, uint32_t *in_fences,
                         unsigned nr_in_fences, bool *queued)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   int ret;

   /* Reset the batch if it's already been issued */
   if (batch->issued) {
      util_dynarray_foreach(&batch->jobs, void *, job)
         memset((*job), 0, 4 * 4);

      /* Reset the tiler before re-issuing the batch */
      if (batch->tiler.ctx_descs.cpu) {
         memcpy(batch->tiler.heap_desc.cpu, &batch->tiler.heap_templ,
                sizeof(batch->tiler.heap_templ));

         struct mali_tiler_context_packed *ctxs = batch->tiler.ctx_descs.cpu;

         for (uint32_t i = 0; i < batch->fb.layer_count; i++)
            memcpy(&ctxs[i], &batch->tiler.ctx_templ, sizeof(*ctxs));
      }

      /* We don't keep track of BO <-> job relationship, so let's just flush the
       * whole desc pool for now. */
      panvk_pool_flush_maps(&cmdbuf->desc_pool);
   }

   /* Flush pending synchronization requests before submitting the job, to
    * make sure things are GPU-visible. */
   pan_kmod_flush_bo_map_syncs(dev->kmod.dev);

   if (batch->vtc_jc.first_job) {
      struct drm_panfrost_submit submit = {
         .bo_handles = (uintptr_t)bos,
         .bo_handle_count = nr_bos,
         .in_syncs = (uintptr_t)in_fences,
         .in_sync_count = nr_in_fences,
         .out_sync = queue->sync,
         .jc = batch->vtc_jc.first_job,
         .requirements =
            batch->needs_cycle_count ? PANFROST_JD_REQ_CYCLE_COUNT : 0,
         .jm_ctx_handle = queue->jm_ctx,
      };

      ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANFROST_SUBMIT, &submit);
      if (ret)
         return vk_queue_set_lost(&queue->vk, "SUBMIT: %m");

      if (PANVK_DEBUG(TRACE) || PANVK_DEBUG(SYNC)) {
         ret = pan_kmod_sync_wait(dev->kmod.dev, &submit.out_sync, 1,
                                  INT64_MAX, 0, NULL);
         if (ret)
            return vk_queue_set_lost(&queue->vk, "SYNCOBJ_WAIT: %m");

         /* If we want to read the descriptors back, we need to invalidate the
          * whole desc pool, otherwise we might end up with stale data. */
         panvk_pool_invalidate_maps(&cmdbuf->desc_pool);
         pan_kmod_flush_bo_map_syncs(dev->kmod.dev);
      }

      if (PANVK_DEBUG(TRACE)) {
         pandecode_jc(dev->debug.decode_ctx, batch->vtc_jc.first_job,
                      phys_dev->kmod.dev->props.gpu_id);
      }

      if (PANVK_DEBUG(DUMP))
         pandecode_dump_mappings(dev->debug.decode_ctx);

      if (PANVK_DEBUG(SYNC))
         pandecode_abort_on_fault(dev->debug.decode_ctx, submit.jc,
                                  phys_dev->kmod.dev->props.gpu_id);
   }

   if (batch->frag_jc.first_job) {
      struct drm_panfrost_submit submit = {
         .bo_handles = (uintptr_t)bos,
         .bo_handle_count = nr_bos,
         .out_sync = queue->sync,
         .jc = batch->frag_jc.first_job,
         .requirements = PANFROST_JD_REQ_FS,
         .jm_ctx_handle = queue->jm_ctx,
      };

      if (batch->vtc_jc.first_job) {
         submit.in_syncs = (uintptr_t)(&queue->sync);
         submit.in_sync_count = 1;
      } else {
         submit.in_syncs = (uintptr_t)in_fences;
         submit.in_sync_count = nr_in_fences;
      }

      ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANFROST_SUBMIT, &submit);
      if (ret)
         return vk_queue_set_lost(&queue->vk, "SUBMIT: %m");

      if (PANVK_DEBUG(TRACE) || PANVK_DEBUG(SYNC)) {
         ret = pan_kmod_sync_wait(dev->kmod.dev, &submit.out_sync, 1,
                                  INT64_MAX, 0, NULL);
         if (ret)
            return vk_queue_set_lost(&queue->vk, "SYNCOBJ_WAIT: %m");

         /* If we want to read the descriptors back, we need to invalidate the
          * whole desc pool, otherwise we might end up with stale data. */
         panvk_pool_invalidate_maps(&cmdbuf->desc_pool);
         pan_kmod_flush_bo_map_syncs(dev->kmod.dev);
      }

      if (PANVK_DEBUG(TRACE))
         pandecode_jc(dev->debug.decode_ctx, batch->frag_jc.first_job,
                      phys_dev->kmod.dev->props.gpu_id);

      if (PANVK_DEBUG(DUMP))
         pandecode_dump_mappings(dev->debug.decode_ctx);

      if (PANVK_DEBUG(SYNC))
         pandecode_abort_on_fault(dev->debug.decode_ctx, submit.jc,
                                  phys_dev->kmod.dev->props.gpu_id);
   }

   if (PANVK_DEBUG(TRACE))
      pandecode_next_frame(dev->debug.decode_ctx);

   batch->issued = true;
   *queued = batch->vtc_jc.first_job || batch->frag_jc.first_job;
   return VK_SUCCESS;
}

/* The fence of the last job chain the queue was given, as a sync file, or -1
 * if the kernel could not export it. */
static int
panvk_queue_export_sync_file(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   struct drm_syncobj_handle handle = {
      .handle = queue->sync,
      .flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE,
      .fd = -1,
   };

   int ret =
      pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &handle);
   if (ret || handle.fd < 0)
      return -1;

   return handle.fd;
}

/* Replace the fence of syncobj by the one in a sync file. */
static int
panvk_queue_import_sync_file(struct panvk_gpu_queue *queue, uint32_t syncobj,
                             int sync_file)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   struct drm_syncobj_handle handle = {
      .handle = syncobj,
      .flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE,
      .fd = sync_file,
   };

   return pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE,
                         &handle);
}

/* Give syncobj the fence of the queue. If that fails, a later wait on
 * syncobj would not wait for the queue, so the queue is lost. */
static VkResult
panvk_queue_transfer_sync(struct panvk_gpu_queue *queue, uint32_t syncobj)
{
   int sync_file = panvk_queue_export_sync_file(queue);
   if (sync_file < 0)
      return vk_queue_set_lost(&queue->vk, "SYNCOBJ_HANDLE_TO_FD: %m");

   VkResult result = VK_SUCCESS;
   if (panvk_queue_import_sync_file(queue, syncobj, sync_file))
      result = vk_queue_set_lost(&queue->vk, "SYNCOBJ_FD_TO_HANDLE: %m");

   close(sync_file);
   return result;
}

/* Replace the fence of the queue sync object with one that signals when all
 * the fences of syncobjs[] have, syncobjs[0] being the queue sync object
 * itself. A submission that queues no job has its waits merged this way, so
 * that its signal operations and everything submitted after it on the queue
 * come after them. If the fences can't be merged, wait for them here, and if
 * even that fails, the queue is lost. */
static VkResult
panvk_queue_merge_waits(struct panvk_gpu_queue *queue, uint32_t *syncobjs,
                        unsigned count)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   int merged_fd = -1;
   int ret = 0;

   assert(count > 0 && syncobjs[0] == queue->sync);

   for (unsigned i = 0; i < count; i++) {
      int fd = -1;

      ret = pan_kmod_sync_export_file(dev->kmod.dev, syncobjs[i], &fd);
      if (ret)
         break;

      if (merged_fd < 0) {
         merged_fd = fd;
         continue;
      }

      const int new_fd = sync_merge("panvk", merged_fd, fd);
      close(fd);
      if (new_fd < 0) {
         ret = -1;
         break;
      }

      close(merged_fd);
      merged_fd = new_fd;
   }

   if (!ret)
      ret = pan_kmod_sync_import_file(dev->kmod.dev, queue->sync, merged_fd);

   if (merged_fd >= 0)
      close(merged_fd);

   if (ret) {
      ret = pan_kmod_sync_wait(dev->kmod.dev, syncobjs, count, INT64_MAX,
                               DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL);
      if (ret)
         return vk_queue_set_lost(&queue->vk, "SYNCOBJ_WAIT: %m");
   }

   return VK_SUCCESS;
}

static void
panvk_add_wait_event_syncobjs(struct panvk_batch *batch, uint32_t *in_fences,
                              unsigned *nr_in_fences)
{
   util_dynarray_foreach(&batch->event_ops, struct panvk_cmd_event_op, op) {
      switch (op->type) {
      case PANVK_EVENT_OP_SET:
         /* Nothing to do yet */
         break;
      case PANVK_EVENT_OP_RESET:
         /* Nothing to do yet */
         break;
      case PANVK_EVENT_OP_WAIT:
         in_fences[(*nr_in_fences)++] = op->event->syncobj;
         break;
      default:
         UNREACHABLE("bad panvk_cmd_event_op type\n");
      }
   }
}

static VkResult
panvk_signal_event_syncobjs(struct panvk_gpu_queue *queue,
                            struct panvk_batch *batch)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   util_dynarray_foreach(&batch->event_ops, struct panvk_cmd_event_op, op) {
      switch (op->type) {
      case PANVK_EVENT_OP_SET: {
         VkResult result = panvk_queue_transfer_sync(queue, op->event->syncobj);
         if (result != VK_SUCCESS)
            return result;
         break;
      }
      case PANVK_EVENT_OP_RESET: {
         struct panvk_event *event = op->event;

         struct drm_syncobj_array objs = {
            .handles = (uint64_t)(uintptr_t)&event->syncobj,
            .count_handles = 1};

         int ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_SYNCOBJ_RESET, &objs);
         if (ret)
            return vk_queue_set_lost(&queue->vk, "SYNCOBJ_RESET: %m");
         break;
      }
      case PANVK_EVENT_OP_WAIT:
         /* Nothing left to do */
         break;
      default:
         UNREACHABLE("bad panvk_cmd_event_op type\n");
      }
   }

   return VK_SUCCESS;
}

VkResult
panvk_per_arch(gpu_queue_submit)(struct vk_queue *vk_queue, struct vk_queue_submit *submit)
{
   struct panvk_gpu_queue *queue = container_of(vk_queue, struct panvk_gpu_queue, vk);
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   unsigned nr_semaphores = submit->wait_count + 1;
   uint32_t semaphores[nr_semaphores];

   semaphores[0] = queue->sync;
   for (unsigned i = 0; i < submit->wait_count; i++) {
      assert(vk_sync_type_is_drm_syncobj(submit->waits[i].sync->type));
      struct vk_drm_syncobj *syncobj =
         vk_sync_as_drm_syncobj(submit->waits[i].sync);

      semaphores[i + 1] = syncobj->syncobj;
   }

   bool queued_jobs = false;

   /* The first job chain of the submission waits for the semaphores. The
    * others wait for the chain submitted before them (queue->sync), which
    * is enough. */
   unsigned nr_waits = nr_semaphores;

   for (uint32_t j = 0; j < submit->command_buffer_count; ++j) {
      struct panvk_cmd_buffer *cmdbuf =
         container_of(submit->command_buffers[j], struct panvk_cmd_buffer, vk);

      list_for_each_entry(struct panvk_batch, batch, &cmdbuf->batches, node) {
         /* The pool BOs the batch can use are those that existed when it was
          * closed. */
         unsigned nr_bos = panvk_pool_mark_num_bos(batch->pool_bos.desc) +
                           panvk_pool_mark_num_bos(batch->pool_bos.varying) +
                           panvk_pool_mark_num_bos(batch->pool_bos.tls) +
                           batch->fb.bo_count + (batch->blit.src ? 1 : 0) +
                           (batch->blit.dst ? 1 : 0) +
                           (batch->vtc_jc.first_tiler ? 1 : 0) +
                           (dev->bc_decode_tables ? 1 : 0) + 1;
         unsigned bo_idx = 0;
         uint32_t bos[nr_bos];

         panvk_pool_get_mark_bo_handles(&cmdbuf->desc_pool,
                                        batch->pool_bos.desc, &bos[bo_idx]);
         bo_idx += panvk_pool_mark_num_bos(batch->pool_bos.desc);

         panvk_pool_get_mark_bo_handles(&cmdbuf->varying_pool,
                                        batch->pool_bos.varying, &bos[bo_idx]);
         bo_idx += panvk_pool_mark_num_bos(batch->pool_bos.varying);

         panvk_pool_get_mark_bo_handles(&cmdbuf->tls_pool, batch->pool_bos.tls,
                                        &bos[bo_idx]);
         bo_idx += panvk_pool_mark_num_bos(batch->pool_bos.tls);

         for (unsigned i = 0; i < batch->fb.bo_count; i++)
            bos[bo_idx++] = pan_kmod_bo_handle(batch->fb.bos[i]);

         if (batch->blit.src)
            bos[bo_idx++] = pan_kmod_bo_handle(batch->blit.src);

         if (batch->blit.dst)
            bos[bo_idx++] = pan_kmod_bo_handle(batch->blit.dst);

         if (batch->vtc_jc.first_tiler)
            bos[bo_idx++] = pan_kmod_bo_handle(dev->tiler_heap->bo);

         if (dev->bc_decode_tables)
            bos[bo_idx++] = pan_kmod_bo_handle(dev->bc_decode_tables->bo);

         /* Every batch lists this one, whether it uses it or not: panfrost
          * makes a job wait for the earlier jobs that share a BO with it, so
          * the jobs that the queues of the device submit run in submission
          * order (see the queue count in panvk_physical_device.c). A
          * submission that queues no job merges its waits into the queue
          * sync object instead.
          */
         bos[bo_idx++] = pan_kmod_bo_handle(dev->sample_positions->bo);
         assert(bo_idx == nr_bos);

         /* Merge identical BO entries. */
         for (unsigned x = 0; x < nr_bos; x++) {
            for (unsigned y = x + 1; y < nr_bos;) {
               if (bos[x] == bos[y])
                  bos[y] = bos[--nr_bos];
               else
                  y++;
            }
         }

         unsigned nr_in_fences = 0;
         unsigned max_wait_event_syncobjs = util_dynarray_num_elements(
            &batch->event_ops, struct panvk_cmd_event_op);
         uint32_t in_fences[nr_semaphores + max_wait_event_syncobjs];
         memcpy(in_fences, semaphores, nr_waits * sizeof(*in_fences));
         nr_in_fences += nr_waits;

         panvk_add_wait_event_syncobjs(batch, in_fences, &nr_in_fences);

         /* The tiler heap is shared by the queues and filled again by each
          * batch: no tiler job of another queue may get between the
          * vertex/tiler/compute chain of a batch and its fragment job. */
         bool queued = false;
         simple_mtx_lock(&dev->jm.submit_lock);
         VkResult result =
            panvk_queue_submit_batch(queue, cmdbuf, batch, bos, nr_bos,
                                     in_fences, nr_in_fences, &queued);
         simple_mtx_unlock(&dev->jm.submit_lock);
         if (result != VK_SUCCESS)
            return result;

         if (queued) {
            queued_jobs = true;
            nr_waits = 1;
         }

         result = panvk_signal_event_syncobjs(queue, batch);
         if (result != VK_SUCCESS)
            return result;
      }
   }

   /* The waits of a submission that queued nothing must still come before
    * its signal operations, which take the queue sync object. */
   if (!queued_jobs && submit->wait_count > 0) {
      VkResult result =
         panvk_queue_merge_waits(queue, semaphores, nr_semaphores);
      if (result != VK_SUCCESS)
         return result;
   }

   /* Transfer the out fence to the semaphores and fences to signal. They all
    * get the same fence, so it is exported once. A signal operation that
    * does not get the fence would let its waiters run too early, so a
    * failure loses the queue. */
   if (submit->signal_count > 0) {
      int sync_file = panvk_queue_export_sync_file(queue);
      if (sync_file < 0)
         return vk_queue_set_lost(&queue->vk, "SYNCOBJ_HANDLE_TO_FD: %m");

      VkResult result = VK_SUCCESS;
      for (unsigned i = 0; i < submit->signal_count; i++) {
         assert(vk_sync_type_is_drm_syncobj(submit->signals[i].sync->type));
         struct vk_drm_syncobj *syncobj =
            vk_sync_as_drm_syncobj(submit->signals[i].sync);

         if (panvk_queue_import_sync_file(queue, syncobj->syncobj,
                                          sync_file)) {
            result =
               vk_queue_set_lost(&queue->vk, "SYNCOBJ_FD_TO_HANDLE: %m");
            break;
         }
      }

      close(sync_file);
      return result;
   }

   return VK_SUCCESS;
}

/* Give the queue a JM context of its own with the requested priority
 * (panfrost 1.5).
 *
 * This does not change the order the jobs of the device run in: every job
 * chain lists the sample positions BO, and the kernel makes a job wait for the
 * earlier jobs that share a BO with it whatever their JM context, so the job
 * chains of all the queues still run in submission order. The priority
 * decides between ready jobs of different DRM files (other processes, GL
 * contexts), and a job timeout only cancels the pending jobs of the queue
 * that hung instead of those of every queue of the DRM file.
 */
static VkResult
panvk_queue_create_jm_ctx(struct panvk_gpu_queue *queue,
                          VkQueueGlobalPriorityKHR priority)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   enum drm_panfrost_jm_ctx_priority jm_prio;

   queue->jm_ctx = 0;

   /* Only the medium priority is reported then, see
    * panvk_get_gpu_queue_priorities(). */
   if (PANVK_DEBUG(JM_DEFAULT_CTX) ||
       !pan_kmod_driver_version_at_least(&dev->kmod.dev->driver, 1, 5)) {
      assert(priority == VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR);
      return VK_SUCCESS;
   }

   switch (priority) {
   case VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR:
      jm_prio = PANFROST_JM_CTX_PRIORITY_LOW;
      break;
   case VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR:
      jm_prio = PANFROST_JM_CTX_PRIORITY_MEDIUM;
      break;
   case VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR:
      jm_prio = PANFROST_JM_CTX_PRIORITY_HIGH;
      break;
   default:
      UNREACHABLE("Priority not reported for the GPU queue family");
   }

   struct drm_panfrost_jm_ctx_create args = {
      .priority = jm_prio,
   };

   if (!pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANFROST_JM_CTX_CREATE, &args)) {
      queue->jm_ctx = args.handle;
      return VK_SUCCESS;
   }

   /* The kernel limits the number of JM contexts of a DRM file, which the
    * devices created from a physical device share. A queue of the medium
    * priority then submits through the default JM context, which has the
    * same priority. */
   if (jm_prio == PANFROST_JM_CTX_PRIORITY_MEDIUM)
      return VK_SUCCESS;

   switch (errno) {
   case EACCES:
   case EPERM:
      return panvk_error(dev, VK_ERROR_NOT_PERMITTED_KHR);
   case EBUSY:
      return panvk_error(dev, VK_ERROR_TOO_MANY_OBJECTS);
   case ENOMEM:
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   default:
      return panvk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,
                          "cannot create a JM context: %s", strerror(errno));
   }
}

VkResult
panvk_per_arch(create_gpu_queue)(struct panvk_device *device,
                                 const VkDeviceQueueCreateInfo *create_info,
                                 uint32_t queue_idx,
                                 struct vk_queue **out_queue)
{
   const VkDeviceQueueGlobalPriorityCreateInfoKHR *priority_info =
      vk_find_struct_const(create_info->pNext,
                           DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR);
   const VkQueueGlobalPriorityKHR priority =
      priority_info ? priority_info->globalPriority
                    : VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;

   struct panvk_gpu_queue *queue = vk_zalloc(&device->vk.alloc, sizeof(*queue), 8,
                                         VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!queue)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result =
      vk_queue_init(&queue->vk, &device->vk, create_info, queue_idx);
   if (result != VK_SUCCESS)
      goto err_free_queue;

   int ret = pan_kmod_sync_create(device->kmod.dev, DRM_SYNCOBJ_CREATE_SIGNALED,
                                  &queue->sync);
   if (ret) {
      result = panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      goto err_finish_queue;
   }

   result = panvk_queue_create_jm_ctx(queue, priority);
   if (result != VK_SUCCESS)
      goto err_destroy_sync;

   queue->vk.driver_submit = panvk_per_arch(gpu_queue_submit);
   *out_queue = &queue->vk;
   return VK_SUCCESS;

err_destroy_sync:
   pan_kmod_sync_destroy(device->kmod.dev, queue->sync);

err_finish_queue:
   vk_queue_finish(&queue->vk);

err_free_queue:
   vk_free(&device->vk.alloc, queue);
   return result;
}

void panvk_per_arch(destroy_gpu_queue)(struct vk_queue *vk_queue)
{
   struct panvk_gpu_queue *queue = container_of(vk_queue, struct panvk_gpu_queue, vk);
   struct panvk_device *dev = to_panvk_device(vk_queue->base.device);

   if (queue->jm_ctx) {
      /* Destroying a JM context stops the jobs still running in it, which
       * never happens to the jobs of the default JM context. Wait for the
       * last job chain of the queue, which comes after all the earlier ones,
       * so that its work is not lost either way. */
      ASSERTED int ret = pan_kmod_sync_wait(
         dev->kmod.dev, &queue->sync, 1, INT64_MAX,
         DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL);
      assert(!ret);

      struct drm_panfrost_jm_ctx_destroy args = {
         .handle = queue->jm_ctx,
      };

      ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANFROST_JM_CTX_DESTROY,
                           &args);
      assert(!ret);
   }

   vk_queue_finish(&queue->vk);
   pan_kmod_sync_destroy(dev->kmod.dev, queue->sync);
   vk_free(&dev->vk.alloc, queue);
}

VkResult
panvk_per_arch(gpu_queue_check_status)(struct vk_queue *vk_queue)
{
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(QueueWaitIdle)(VkQueue _queue)
{
   VK_FROM_HANDLE(panvk_gpu_queue, queue, _queue);
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   /* we need to use vk_common_QueueWaitIdle if we ever go threaded */
   assert(queue->vk.submit.mode != VK_QUEUE_SUBMIT_MODE_THREADED);

   if (vk_device_is_lost(&dev->vk)) {
      /* Check printf buffer one more time before exiting */
      u_printf_with_ctx(stdout, &dev->printf.ctx);
      return VK_ERROR_DEVICE_LOST;
   }

   int ret = pan_kmod_sync_wait(dev->kmod.dev, &queue->sync, 1, INT64_MAX,
                                DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL);
   if (ret)
      return vk_queue_set_lost(&queue->vk, "SYNCOBJ_WAIT: %m");

   return VK_SUCCESS;
}
