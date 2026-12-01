/*
 * Copyright 2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <stdatomic.h>
#include <stdint.h>
#include "compiler/libcl/libcl.h"
#include "genxml/gen_macros.h"

#pragma once

#if (PAN_ARCH == 6 || PAN_ARCH == 7)
/* Keep in sync with panvk_varying_buf_id */
enum panlib_varying_buf_id {
   PANLIB_VARY_BUF_GENERAL,
   PANLIB_VARY_BUF_POSITION,
   PANLIB_VARY_BUF_PSIZ,

   /* Keep last */
   PANLIB_VARY_BUF_MAX,
};

struct libpan_draw_helper_index_min_max_result {
    uint32_t min;
    uint32_t max;
};

struct libpan_draw_helper_attrib_buf_info {
    uint32_t divisor;
    uint32_t stride;
    bool per_instance;
};

struct libpan_draw_helper_attrib_info {
    uint32_t base_offset;

    /* When the attribute is per instance, the stride otherwise 0 */
    uint32_t stride;
};
#endif

#if PAN_ARCH == 9
/* Offset to pass to panlib_draw_indirect_array_helper() for a draw parameter
 * that the shader doesn't read: nothing is written. */
#define PANLIB_JM_NO_SYSVAL (~0u)

/* What the draw helper needs to know about a per-instance vertex attribute
 * to fold the base instance in its attribute descriptor:
 *
 *    descriptor offset = offset + firstInstance * stride
 *
 * The helper takes a table of those, indexed by attribute location. */
struct panlib_jm_instance_attrib {
   /* Offset of the attribute in its vertex buffer for base instance 0. */
   uint32_t offset;

   /* Stride of the vertex buffer binding. */
   uint32_t stride;
};
#endif
