/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_DISPATCH_H
#define PANVK_CMD_DISPATCH_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "pan_desc.h"

#include "panvk_physical_device.h"
#include "panvk_shader.h"

enum panvk_cmd_compute_dirty_state {
   PANVK_CMD_COMPUTE_DIRTY_CS,
   PANVK_CMD_COMPUTE_DIRTY_DESC_STATE,
   PANVK_CMD_COMPUTE_DIRTY_PUSH_UNIFORMS,
   PANVK_CMD_COMPUTE_DIRTY_STATE_COUNT,
};

struct panvk_cmd_compute_state {
   struct panvk_descriptor_state desc_state;
   const struct panvk_shader *shader;
   struct panvk_compute_sysvals sysvals;
   uint64_t push_uniforms;
   struct {
      struct panvk_shader_desc_state desc;
   } cs;
   BITSET_DECLARE(dirty, PANVK_CMD_COMPUTE_DIRTY_STATE_COUNT);
};

#define compute_state_dirty(__cmdbuf, __name)                                  \
   BITSET_TEST((__cmdbuf)->state.compute.dirty,                                \
               PANVK_CMD_COMPUTE_DIRTY_##__name)

#define compute_state_set_dirty(__cmdbuf, __name)                              \
   BITSET_SET((__cmdbuf)->state.compute.dirty, PANVK_CMD_COMPUTE_DIRTY_##__name)

#define compute_state_clear_all_dirty(__cmdbuf)                                \
   BITSET_ZERO((__cmdbuf)->state.compute.dirty)

#define clear_dirty_after_dispatch(__cmdbuf)                                   \
   do {                                                                        \
      compute_state_clear_all_dirty(__cmdbuf);                                 \
   } while (0)

#define set_compute_sysval(__cmdbuf, __dirty, __name, __val)                   \
   do {                                                                        \
      struct panvk_compute_sysvals __new_sysval;                               \
      __new_sysval.__name = (__val);                                           \
      if (memcmp(&(__cmdbuf)->state.compute.sysvals.__name,                    \
                 &__new_sysval.__name, sizeof(__new_sysval.__name))) {         \
         (__cmdbuf)->state.compute.sysvals.__name = __new_sysval.__name;       \
         BITSET_SET_RANGE(__dirty, sysval_fau_start(compute, __name),          \
                          sysval_fau_end(compute, __name));                    \
      }                                                                        \
   } while (0)

#if PAN_ARCH >= 10
enum panvk_csf_barrier {
   PANVK_CSF_BARRIER_SYNC,
   PANVK_CSF_BARRIER_WAIT,
};

void panvk_per_arch(cmd_signal_barrier)(
   struct panvk_cmd_buffer *cmdbuf, enum panvk_csf_barrier barrier);
#endif

struct panvk_dispatch_info {
   struct {
      uint32_t x, y, z;
   } wg_base;

   struct {
      struct {
         uint32_t x, y, z;
      } wg_count;
   } direct;

   struct {
      uint64_t buffer_dev_addr;
   } indirect;

#if PAN_ARCH >= 10
   enum panvk_csf_barrier barrier;
#endif
};

void panvk_per_arch(cmd_prepare_dispatch_sysvals)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_dispatch_info *info);

uint64_t panvk_per_arch(cmd_dispatch_prepare_tls)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader_variant *shader,
   const struct pan_compute_dim *dim, bool indirect);

#if PAN_ARCH >= 9
static inline void
panvk_per_arch(calculate_task_axis_and_increment)(
   const struct panvk_shader_variant *shader,
   struct panvk_physical_device *phys_dev, const struct pan_compute_dim *wg_dim,
   unsigned *task_axis, unsigned *task_increment)
{
   /* Pick the task_axis and task_increment to maximize thread
    * utilization. */
   const struct pan_kmod_dev_props *props = &phys_dev->kmod.dev->props;
   const unsigned max_thread_cnt =
      pan_compute_max_thread_count(props, shader->info.work_reg_count);
   const unsigned threads_per_wg = shader->cs.local_size.x *
                                   shader->cs.local_size.y *
                                   shader->cs.local_size.z;
   const unsigned wg_count[3] = {wg_dim->x, wg_dim->y, wg_dim->z};
   /* The product of three 32-bit counts can wrap around in 32 bits, and so
    * can the rounding of a total close to 2^32 below, which would leave zero
    * workgroups per core. Compute in 64 bits and saturate the total to
    * UINT32_MAX: that many workgroups are far more than one task takes, so
    * the split doesn't depend on how much larger the real total is. */
   uint64_t total_wgs = MIN2((uint64_t)wg_dim->x * wg_dim->y, UINT32_MAX);
   total_wgs = MIN2(total_wgs * wg_dim->z, UINT32_MAX);
   const unsigned total_cores = util_bitcount64(phys_dev->compute_core_mask);
   /* Split workgroups among cores evenly. */
   const unsigned wgs_per_core = DIV_ROUND_UP(total_wgs, total_cores);
   unsigned threads_per_task;
   unsigned wgs_per_task;

   if (!total_wgs) {
      *task_axis = MALI_TASK_AXIS_X;
      *task_increment = 1;
      return;
   }

   /* We used to maximize threads_per_task, but that is ideal when the system
    * has a single gpu client. When there are multiple gpu clients, we want
    * smaller threads_per_task such that cores can be more fairly shared among
    * the clients.
    */
   threads_per_task = DIV_ROUND_UP(max_thread_cnt, props->max_tasks_per_core);

   wgs_per_task = threads_per_task / threads_per_wg;
   wgs_per_task = CLAMP(wgs_per_task, 1, wgs_per_core);

   *task_axis = MALI_TASK_AXIS_X;
   *task_increment = wgs_per_task;
   for (unsigned i = 0; i < 2; i++) {
      if (*task_increment <= wg_count[i])
         break;

      (*task_axis)++;
      *task_increment /= wg_count[i];
   }

   assert(*task_axis <= MALI_TASK_AXIS_Z);
   assert(*task_increment > 0);
}
#endif

#endif
