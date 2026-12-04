/*
 * Copyright 2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <xf86drm.h>

#include "pan_bo.h"
#include "pan_device.h"
#include "pan_trace.h"
#include "pan_util.h"
#include "wrap.h"

#include "util/os_mman.h"

#include "util/u_inlines.h"
#include "util/u_math.h"

/* This file implements a userspace BO cache. Allocating and freeing
 * GPU-visible buffers is very expensive, and even the extra kernel roundtrips
 * adds more work than we would like at this point. So caching BOs in userspace
 * solves both of these problems and does not require kernel updates.
 *
 * Cached BOs are sorted into a bucket based on rounding their size down to the
 * nearest power-of-two. Each bucket contains a linked list of free panfrost_bo
 * objects. Putting a BO into the cache is accomplished by adding it to the
 * corresponding bucket. Getting a BO from the cache consists of finding the
 * appropriate bucket and sorting. A cache eviction is a kernel-level free of a
 * BO and removing it from the bucket. We special case evicting all BOs from
 * the cache, since that's what helpful in practice and avoids extra logic
 * around the linked list.
 */

static uint32_t
to_kmod_bo_flags(uint32_t flags)
{
   uint32_t kmod_bo_flags = 0;

   if (flags & PAN_BO_EXECUTE)
      kmod_bo_flags |= PAN_KMOD_BO_FLAG_EXECUTABLE;
   if (flags & PAN_BO_GROWABLE)
      kmod_bo_flags |= PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT;
   if (flags & PAN_BO_INVISIBLE)
      kmod_bo_flags |= PAN_KMOD_BO_FLAG_NO_MMAP;

   return kmod_bo_flags;
}

static void
reset_bo_slot(struct panfrost_bo *bo)
{
   *bo = (struct panfrost_bo){
      .seqno = bo->seqno,
   };
}

UNUSED static bool
bo_slot_is_free(struct panfrost_bo *bo)
{
   struct panfrost_bo expected = {
      .seqno = bo->seqno,
   };

   return !memcmp(bo, &expected, sizeof(*bo));
}

static struct panfrost_bo *
panfrost_bo_alloc(struct panfrost_device *dev, size_t size, uint32_t flags,
                  const char *label)
{
   struct pan_kmod_vm *exclusive_vm =
      !(flags & PAN_BO_SHAREABLE) ? dev->kmod.vm : NULL;
   struct pan_kmod_bo *kmod_bo;
   struct panfrost_bo *bo;

   kmod_bo = pan_kmod_bo_alloc(dev->kmod.dev, exclusive_vm, size,
                               to_kmod_bo_flags(flags));

   if (kmod_bo == NULL)
      goto err_alloc;

   bo = pan_lookup_bo(dev, kmod_bo->handle);
   assert(bo_slot_is_free(bo));
   bo->kmod_bo = kmod_bo;

   struct pan_kmod_vm_op vm_op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va =
         {
            .start = PAN_KMOD_VM_MAP_AUTO_VA,
            .size = bo->kmod_bo->size,
         },
      .map =
         {
            .bo = bo->kmod_bo,
            .bo_offset = 0,
         },
   };

   int ret =
      pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vm_op, 1);

   if (ret)
      goto err_bind;

   bo->ptr.gpu = vm_op.va.start;
   bo->flags = flags;
   bo->dev = dev;
   simple_mtx_init(&bo->lock, mtx_plain);
   return bo;

err_bind:
   pan_kmod_bo_put(kmod_bo);
   reset_bo_slot(bo);
err_alloc:
   return NULL;
}

static void
panfrost_bo_munmap(struct panfrost_bo *bo)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   if (!bo->ptr.cpu)
      return;

   if (os_munmap((void *)(uintptr_t)bo->ptr.cpu, panfrost_bo_size(bo))) {
      mesa_loge("munmap failed: %s", strerror(errno));
      abort();
   }

   bo->ptr.cpu = NULL;
}

static void
panfrost_bo_free(struct panfrost_bo *bo)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   panfrost_bo_munmap(bo);

   struct pan_kmod_bo *kmod_bo = bo->kmod_bo;
   struct pan_kmod_vm *vm = bo->dev->kmod.vm;
   uint64_t gpu_va = bo->ptr.gpu;

   /* reset_bo_slot() will undo the poisoning done in simple_mtx_destroy(), but
    * we need it for the valgrind annotation.
    */
   simple_mtx_destroy(&bo->lock);

   /* BO will be freed with the sparse array, but zero to indicate free */
   reset_bo_slot(bo);

   struct pan_kmod_vm_op vm_op = {
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va =
         {
            .start = gpu_va,
            .size = kmod_bo->size,
         },
   };

   ASSERTED int ret = pan_kmod_vm_bind(
      vm, PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT, &vm_op, 1);
   assert(!ret);

   pan_kmod_bo_put(kmod_bo);
}

/* Helper to calculate the bucket index of a BO */

static unsigned
pan_bucket_index(unsigned size)
{
   /* Round down to POT to compute a bucket index */

   unsigned bucket_index = util_logbase2(size);

   /* Clamp the bucket index; all huge allocations will be
    * sorted into the largest bucket */

   bucket_index = CLAMP(bucket_index, MIN_BO_CACHE_BUCKET, MAX_BO_CACHE_BUCKET);

   /* Reindex from 0 */
   return (bucket_index - MIN_BO_CACHE_BUCKET);
}

static struct list_head *
pan_bucket(struct panfrost_device *dev, unsigned size)
{
   return &dev->bo_cache.buckets[pan_bucket_index(size)];
}

/* Telling the kernel that a cached BO may be purged, and that it may not when
 * the BO is taken back, costs two MADVISE ioctls per trip through the cache,
 * a trip the memory pool of every batch makes. So a BO entering the cache is
 * only marked purgeable once it has sat there unused for more than a second,
 * or as soon as the unmarked cached BOs add up to more than
 * PAN_BO_CACHE_MAX_UNMARKED_SIZE, which bounds the cached memory the kernel
 * cannot reclaim. A BO reused within a second costs no MADVISE at all.
 */
#define PAN_BO_CACHE_MAX_UNMARKED_SIZE (1024 * 1024)

static void
panfrost_bo_cache_mark_purgeable(struct panfrost_device *dev,
                                 struct panfrost_bo *bo)
{
   list_del(&bo->unmarked_link);
   dev->bo_cache.unmarked_size -= panfrost_bo_size(bo);

   /* The kernel cannot reclaim the pages of a GEM shmem object while a CPU
    * mapping of it exists, so the mapping goes first.
    */
   panfrost_bo_munmap(bo);
   pan_kmod_bo_make_evictable(bo->kmod_bo);

   /* Give the kernel the cache's label too, now that the BO may stay a
    * while, to help debug BO cache memory usage issues.
    */
   panfrost_bo_set_label(bo, "Unused (BO cache)");
}

/* Take a BO out of the cache. Returns whether the kernel had been told it may
 * purge the BO. */
static bool
panfrost_bo_cache_remove(struct panfrost_device *dev, struct panfrost_bo *bo)
{
   list_del(&bo->bucket_link);
   list_del(&bo->lru_link);

   if (!list_is_linked(&bo->unmarked_link))
      return true;

   list_del(&bo->unmarked_link);
   dev->bo_cache.unmarked_size -= panfrost_bo_size(bo);
   return false;
}

/* Tries to fetch a BO of sufficient size with the appropriate flags from the
 * BO cache. If it succeeds, it returns that BO and removes the BO from the
 * cache. If it fails, it returns NULL signaling the caller to allocate a new
 * BO. */

static struct panfrost_bo *
panfrost_bo_cache_fetch(struct panfrost_device *dev, size_t size,
                        uint32_t flags, const char *label, bool dontwait)
{
   pthread_mutex_lock(&dev->bo_cache.lock);
   struct list_head *bucket = pan_bucket(dev, size);
   struct panfrost_bo *bo = NULL;

   /* Iterate the bucket looking for something suitable */
   list_for_each_entry_safe(struct panfrost_bo, entry, bucket, bucket_link) {
      if (panfrost_bo_size(entry) < size || entry->flags != flags)
         continue;

      /* If the oldest BO in the cache is busy, likely so is
       * everything newer, so bail. */
      if (!panfrost_bo_wait(entry, dontwait ? 0 : INT64_MAX, true))
         break;

      /* This one works, splice it out of the cache */
      bool purgeable = panfrost_bo_cache_remove(dev, entry);

      if (purgeable && !pan_kmod_bo_make_unevictable(entry->kmod_bo)) {
         panfrost_bo_free(entry);
         continue;
      }
      /* Let's go! */
      bo = entry;
      break;
   }
   pthread_mutex_unlock(&dev->bo_cache.lock);

   return bo;
}

static void
panfrost_bo_cache_evict_stale_bos(struct panfrost_device *dev)
{
   struct timespec time;

   clock_gettime(CLOCK_MONOTONIC, &time);
   list_for_each_entry_safe(struct panfrost_bo, entry, &dev->bo_cache.lru,
                            lru_link) {
      /* We want all entries that have been used more than 1 sec
       * ago to be dropped, others can be kept.
       * Note the <= 2 check and not <= 1. It's here to account for
       * the fact that we're only testing ->tv_sec, not ->tv_nsec.
       * That means we might keep entries that are between 1 and 2
       * seconds old, but we don't really care, as long as unused BOs
       * are dropped at some point.
       */
      if (time.tv_sec - entry->last_used <= 2)
         break;

      panfrost_bo_cache_remove(dev, entry);
      panfrost_bo_free(entry);
   }

   /* Mark the BOs that have been unused for more than a second, i.e. whose
    * tv_sec differs by 2 or more.
    */
   list_for_each_entry_safe(struct panfrost_bo, entry,
                            &dev->bo_cache.unmarked, unmarked_link) {
      if (time.tv_sec - entry->last_used < 2)
         break;

      panfrost_bo_cache_mark_purgeable(dev, entry);
   }
}

/* Tries to add a BO to the cache. Returns if it was
 * successful */

static bool
panfrost_bo_cache_put(struct panfrost_bo *bo)
{
   struct panfrost_device *dev = bo->dev;

   if (bo->flags & PAN_BO_SHARED || dev->debug & PAN_DBG_NO_CACHE)
      return false;

   /* Must be first */
   pthread_mutex_lock(&dev->bo_cache.lock);

   struct list_head *bucket = pan_bucket(dev, MAX2(panfrost_bo_size(bo), 4096));
   struct timespec time;

   /* Drop the label, which may be owned by the last user of the BO. The
    * kernel gets the cache's label when the BO is marked purgeable:
    * relabelling every BO there on its way into the cache and again when it
    * is taken back would cost two ioctls per trip through the cache.
    */
   panfrost_bo_replace_label(bo, "Unused (BO cache)", false);

   /* Add us to the bucket */
   list_addtail(&bo->bucket_link, bucket);

   /* Add us to the LRU list and update the last_used field. */
   list_addtail(&bo->lru_link, &dev->bo_cache.lru);
   clock_gettime(CLOCK_MONOTONIC, &time);
   bo->last_used = time.tv_sec;

   /* The kernel is told later that it may purge the BO, see
    * PAN_BO_CACHE_MAX_UNMARKED_SIZE. Over that size, the BOs that have been
    * in the cache the longest are marked now.
    */
   list_addtail(&bo->unmarked_link, &dev->bo_cache.unmarked);
   dev->bo_cache.unmarked_size += panfrost_bo_size(bo);

   while (dev->bo_cache.unmarked_size > PAN_BO_CACHE_MAX_UNMARKED_SIZE) {
      panfrost_bo_cache_mark_purgeable(
         dev, list_first_entry(&dev->bo_cache.unmarked, struct panfrost_bo,
                               unmarked_link));
   }

   /* Let's do some cleanup in the BO cache while we hold the
    * lock.
    */
   panfrost_bo_cache_evict_stale_bos(dev);

   /* Must be last */
   pthread_mutex_unlock(&dev->bo_cache.lock);
   return true;
}

/* Evicts all BOs from the cache. Called during context
 * destroy or during low-memory situations (to free up
 * memory that may be unused by us just sitting in our
 * cache, but still reserved from the perspective of the
 * OS) */

void
panfrost_bo_cache_evict_all(struct panfrost_device *dev)
{
   pthread_mutex_lock(&dev->bo_cache.lock);
   for (unsigned i = 0; i < ARRAY_SIZE(dev->bo_cache.buckets); ++i) {
      struct list_head *bucket = &dev->bo_cache.buckets[i];

      list_for_each_entry_safe(struct panfrost_bo, entry, bucket, bucket_link) {
         panfrost_bo_cache_remove(dev, entry);
         panfrost_bo_free(entry);
      }
   }
   pthread_mutex_unlock(&dev->bo_cache.lock);
}

int
panfrost_bo_mmap(struct panfrost_bo *bo)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   if (p_atomic_read(&bo->ptr.cpu))
      return 0;

   void *cpu =
      pan_kmod_bo_mmap(bo->kmod_bo, PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
   if (cpu == MAP_FAILED)
      return -1;

   /* Unsynchronized buffer maps may come from another thread than the
    * context's (pipe_caps::map_unsynchronized_thread_safe): if a mapping
    * was installed meanwhile, keep that one.
    */
   if (p_atomic_cmpxchg_ptr(&bo->ptr.cpu, NULL, cpu) != NULL)
      os_munmap(cpu, panfrost_bo_size(bo));

   return 0;
}

struct panfrost_bo *
panfrost_bo_create(struct panfrost_device *dev, size_t size, uint32_t flags,
                   const char *label)
{
   assert(label);
   PAN_TRACE_SCOPE(PAN_TRACE_GL_BO, "%s size=%zu label=\"%s\"", __func__,
                   size, label);

   struct panfrost_bo *bo;

   if (dev->debug & PAN_DBG_DUMP) {
      /* Make sure to CPU-map all BOs except growable ones, so that
         we can dump them when PAN_MESA_DEBUG=dump. */
      if (!(flags & PAN_BO_GROWABLE)) {
         flags &= ~PAN_BO_INVISIBLE;
      }
      flags &= ~PAN_BO_DELAY_MMAP;
   }
   /* Kernel will fail (confusingly) with EPERM otherwise */
   assert(size > 0);

   /* To maximize BO cache usage, don't allocate tiny BOs */
   size = ALIGN_POT(size, 4096);

   /* GROWABLE BOs cannot be mmapped */
   if (flags & PAN_BO_GROWABLE)
      assert(flags & PAN_BO_INVISIBLE);

   /* Ideally, we get a BO that's ready in the cache, or allocate a fresh
    * BO. If allocation fails, we can try waiting for something in the
    * cache. But if there's no nothing suitable, we should flush the cache
    * to make space for the new allocation.
    */
   bo = panfrost_bo_cache_fetch(dev, size, flags, label, true);
   if (!bo)
      bo = panfrost_bo_alloc(dev, size, flags, label);
   if (!bo)
      bo = panfrost_bo_cache_fetch(dev, size, flags, label, false);
   if (!bo) {
      panfrost_bo_cache_evict_all(dev);
      bo = panfrost_bo_alloc(dev, size, flags, label);
   }

   if (!bo)
      return NULL;

   /* Only mmap now if we know we need to. For CPU-invisible buffers, we
    * never map since we don't care about their contents; they're purely
    * for GPU-internal use. But we do trace them anyway. */

   if (!(flags & (PAN_BO_INVISIBLE | PAN_BO_DELAY_MMAP))) {
      if (panfrost_bo_mmap(bo)) {
         panfrost_bo_free(bo);
         return NULL;
      }
   }

   p_atomic_set(&bo->refcnt, 1);

   if (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC)) {
      if (flags & PAN_BO_INVISIBLE)
         pandecode_inject_mmap(dev->decode_ctx, bo->ptr.gpu, NULL,
                               panfrost_bo_size(bo), NULL);
      else if (!(flags & PAN_BO_DELAY_MMAP))
         pandecode_inject_mmap(dev->decode_ctx, bo->ptr.gpu, bo->ptr.cpu,
                               panfrost_bo_size(bo), NULL);
   }

   panfrost_bo_set_label(bo, label);
   bo->seqno++;

   return bo;
}

void
panfrost_bo_reference(struct panfrost_bo *bo)
{
   if (bo) {
      ASSERTED int count = p_atomic_inc_return(&bo->refcnt);
      assert(count != 1);
   }
}

void
panfrost_bo_unreference(struct panfrost_bo *bo)
{
   if (!bo)
      return;

   struct panfrost_device *dev = bo->dev;

   /* Don't return to cache if there are still references */
   assert(p_atomic_read(&bo->refcnt) > 0);
   if (p_atomic_dec_return(&bo->refcnt))
      return;

   pthread_mutex_lock(&dev->bo_map_lock);

   /* Someone might have imported this BO while we were waiting for the
    * lock, let's make sure it's still not referenced before freeing it.
    * We also need to check bo->dev again, because it might be that the
    * counter got briefly increased and decreased by the other thread
    * which also managed to acquire the lock before us. In that case,
    * the slot has been returned already.
    */
   if (bo->dev && p_atomic_read(&bo->refcnt) == 0) {
      /* A BO that goes to the cache keeps its CPU mapping until the cache
       * marks it purgeable, see panfrost_bo_cache_mark_purgeable(): taking it
       * back before that costs no mmap and no page faults on the pages it had
       * touched. The mapping is dropped here on 32-bit systems, whose address
       * space is too small to hold the mappings of unused BOs, and when
       * overflow checking has changed the protection of pool BO pages.
       */
      bool drop_map = sizeof(void *) < 8;
#ifdef PAN_DBG_OVERFLOW
      drop_map |= (dev->debug & PAN_DBG_OVERFLOW) != 0;
#endif
      if (drop_map)
         panfrost_bo_munmap(bo);

      if (dev->debug & (PAN_DBG_TRACE | PAN_DBG_SYNC))
         pandecode_inject_free(dev->decode_ctx, bo->ptr.gpu,
                               panfrost_bo_size(bo));

      /* Rather than freeing the BO now, we'll cache the BO for later
       * allocations if we're allowed to.
       */
      if (!panfrost_bo_cache_put(bo))
         panfrost_bo_free(bo);
   }
   pthread_mutex_unlock(&dev->bo_map_lock);
}

struct panfrost_bo *
panfrost_bo_import(struct panfrost_device *dev, int fd)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   struct panfrost_bo *bo;
   struct pan_kmod_bo *kmod_bo;
   unsigned gem_handle;

   pthread_mutex_lock(&dev->bo_map_lock);
   /* Import via pan_kmod_bo_import - it handles drmPrimeFDToHandle internally */
   kmod_bo = pan_kmod_bo_import(dev->kmod.dev, fd);
   if (!kmod_bo) {
      pthread_mutex_unlock(&dev->bo_map_lock);
      return NULL;
   }

   /* Look up panfrost_bo by the GEM handle from kmod_bo */
   gem_handle = pan_kmod_bo_handle(kmod_bo);
   bo = pan_lookup_bo(dev, gem_handle);

   if (!bo->dev) {
      bo->dev = dev;
      bo->kmod_bo = kmod_bo; /* Take ownership of kmod_bo reference */

      struct pan_kmod_vm_op vm_op = {
         .type = PAN_KMOD_VM_OP_TYPE_MAP,
         .va =
            {
               .start = PAN_KMOD_VM_MAP_AUTO_VA,
               .size = bo->kmod_bo->size,
            },
         .map =
            {
               .bo = bo->kmod_bo,
               .bo_offset = 0,
            },
      };

      ASSERTED int ret = pan_kmod_vm_bind(
         dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vm_op, 1);
      assert(!ret);

      bo->ptr.gpu = vm_op.va.start;
      bo->flags = PAN_BO_SHARED;
      p_atomic_set(&bo->refcnt, 1);

      /* mmap imported BOs when PAN_MESA_DEBUG=dump */
      if ((dev->debug & PAN_DBG_DUMP) && panfrost_bo_mmap(bo))
         mesa_loge("failed to mmap");
   } else {
      /* pan_kmod_bo_import already incremented kmod_bo->refcnt,
       * but we already have a reference in bo->kmod_bo,
       * so release this extra kmod_bo reference.
       */
      pan_kmod_bo_put(kmod_bo);

      /* We can't use panfrost_bo_reference() here because we might
       * be racing with panfrost_bo_unreference() which released
       * the ref it had but didn't acquire the lock to release the
       * slot yet. It's safe to unconditionally increment the counter
       * without checking if it's > 0 in that case, because we have
       * the lock held, and we know panfrost_bo_unreference() will
       * back off after acquiring the lock if it sees a refcnt > 0.
       */
      assert(p_atomic_read(&bo->refcnt) >= 0);
      p_atomic_inc(&bo->refcnt);
   }
   pthread_mutex_unlock(&dev->bo_map_lock);

   return bo;
}

int
panfrost_bo_export(struct panfrost_bo *bo)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_BO);

   int ret = pan_kmod_bo_export(bo->kmod_bo);
   if (ret >= 0) {
      simple_mtx_lock(&bo->lock);
      bo->flags |= PAN_BO_SHARED;
      simple_mtx_unlock(&bo->lock);
   }

   return ret;
}

struct panfrost_bo *
panfrost_bo_from_kmod_bo(struct panfrost_device *dev,
                         struct pan_kmod_bo *kmod_bo)
{
   if (!kmod_bo)
      return NULL;

   struct panfrost_bo *bo = pan_lookup_bo(dev, pan_kmod_bo_handle(kmod_bo));
   assert(bo->kmod_bo == kmod_bo);

   return bo;
}

const char *
panfrost_bo_replace_label(struct panfrost_bo *bo, const char *label,
                          bool set_kernel_label)
{
   simple_mtx_lock(&bo->lock);
   const char *old_label = bo->label;

   bo->label = label;

   if (set_kernel_label)
      pan_kmod_set_bo_label(bo->dev->kmod.dev, bo->kmod_bo, label);

   simple_mtx_unlock(&bo->lock);

   return old_label;
}
