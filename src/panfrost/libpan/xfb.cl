/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"
#include "poly/geometry.h"

#if PAN_ARCH == 9
/* Transform feedback on the Job Manager (VK_EXT_transform_feedback). While
 * transform feedback is active, the number of bytes captured in each buffer
 * lives in a block of POLY_MAX_SO_BUFFERS 32-bit words that the pre-GS
 * kernel of src/poly reads and advances for each draw
 * (poly_geometry_params::xfb_offs_ptrs). The kernels below move those
 * offsets from and to the counter buffers of the application, which are only
 * 4 bytes long and need not be aligned.
 *
 * Each is dispatched with panlib_1d(1), behind everything queued before
 * it. */

static inline uint32_t
load_counter(uint64_t addr)
{
   constant uint8_t *bytes = (constant uint8_t *)addr;

   return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
          ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static inline void
store_counter(uint64_t addr, uint32_t value)
{
   global uint8_t *bytes = (global uint8_t *)addr;

   for (uint32_t i = 0; i < 4; i++)
      bytes[i] = value >> (8 * i);
}

/* vkCmdBeginTransformFeedbackEXT(): capture resumes where the counter buffer
 * of a buffer says, and starts at offset zero in a buffer that has none
 * (null address). */
KERNEL(1)
panlib_xfb_load_offsets(global uint32_t *offsets, uint64_t counter0,
                        uint64_t counter1, uint64_t counter2,
                        uint64_t counter3)
{
   const uint64_t counters[POLY_MAX_SO_BUFFERS] = {
      counter0,
      counter1,
      counter2,
      counter3,
   };

   for (uint32_t i = 0; i < POLY_MAX_SO_BUFFERS; i++)
      offsets[i] = counters[i] ? load_counter(counters[i]) : 0;
}

/* vkCmdEndTransformFeedbackEXT(): the buffers that have a counter buffer get
 * their offset stored in it. */
KERNEL(1)
panlib_xfb_store_offsets(constant uint32_t *offsets, uint64_t counter0,
                         uint64_t counter1, uint64_t counter2,
                         uint64_t counter3)
{
   const uint64_t counters[POLY_MAX_SO_BUFFERS] = {
      counter0,
      counter1,
      counter2,
      counter3,
   };

   for (uint32_t i = 0; i < POLY_MAX_SO_BUFFERS; i++) {
      if (counters[i])
         store_counter(counters[i], offsets[i]);
   }
}

/* vkCmdDrawIndirectByteCountEXT(): the draw has as many vertices as were
 * captured in a buffer, whose counter is a byte count. Writes the
 * VkDrawIndirectCommand of that draw. */
KERNEL(1)
panlib_xfb_byte_count_draw(global uint32_t *cmd, uint64_t counter,
                           uint32_t counter_offset, uint32_t vertex_stride,
                           uint32_t instance_count, uint32_t first_instance)
{
   const uint32_t byte_count = load_counter(counter);

   cmd[0] = byte_count > counter_offset
               ? (byte_count - counter_offset) / vertex_stride
               : 0;
   cmd[1] = instance_count;
   cmd[2] = 0;
   cmd[3] = first_instance;
}
#endif
