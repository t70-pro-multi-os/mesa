/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_ROBUST2_H
#define PANVK_ROBUST2_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#if PAN_ARCH == 9

#include "util/bitset.h"
#include "nir.h"

#include "panvk_macros.h"

struct panvk_cmd_buffer;
struct vk_pipeline_robustness_state;

/* robustBufferAccess2 on v9.
 *
 * Buffer loads, texel buffer accesses and vertex attribute fetches are bounds
 * checked by the hardware against the size in their descriptors, but what an
 * out-of-bounds access returns is not specified for v9, and
 * robustBufferAccess2 asks for exact values: zeros, with (0, 0, 1) in the
 * components a format doesn't have. So the shader checks the bounds itself
 * and selects those values, see jm/panvk_vX_nir_lower_robust2.c. The shader
 * side assumes, like robustBufferAccess, that an access it still issues out
 * of bounds does not fault.
 *
 * Inline uniform blocks are read from the descriptor set itself, not through
 * a buffer descriptor, and are left alone.
 *
 * Vertex attributes: an attribute is in bounds if it lies entirely in the
 * range bound to its binding,
 *
 *    element * stride + offset + format size <= range
 *
 * where element is the vertex index, or for a per-instance attribute
 * firstInstance + instance / divisor (firstInstance when the divisor is
 * zero). The CPU computes per location, in the vs_robust2 graphics sysvals:
 *
 *  - elements: the number of elements the attribute is in bounds for,
 *    counting from element 0;
 *  - unbounded: set when the stride is zero and the attribute is in bounds,
 *    whatever the element;
 *  - per_instance and divisor: the input rate and divisor of the binding;
 *  - no_alpha: set when the format has no alpha channel, an out-of-bounds
 *    attribute then reads (0, 0, 0, 1) instead of zeros.
 *
 * firstInstance comes from the base instance sysval, which the draw helper
 * writes for indirect draws, so the bounds don't depend on the draw.
 */

bool panvk_per_arch(nir_lower_robust2)(
   nir_shader *nir, const struct vk_pipeline_robustness_state *rs);

bool panvk_per_arch(nir_lower_robust2_vs_inputs)(nir_shader *nir);

void panvk_per_arch(cmd_prepare_vs_robust2_sysvals)(
   struct panvk_cmd_buffer *cmdbuf, BITSET_WORD *dirty_sysvals);

#endif /* PAN_ARCH == 9 */

#endif /* PANVK_ROBUST2_H */
