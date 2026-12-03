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

#include "nir.h"

#include "panvk_macros.h"

struct vk_pipeline_robustness_state;

/* robustBufferAccess2 on v9.
 *
 * Buffer loads and texel buffer accesses are bounds checked by the hardware
 * against the size in their descriptors, but what an out-of-bounds access
 * returns is not specified for v9, and
 * robustBufferAccess2 asks for exact values: zeros, with (0, 0, 1) in the
 * components a format doesn't have. So the shader checks the bounds itself
 * and selects those values, see jm/panvk_vX_nir_lower_robust2.c. The shader
 * side assumes, like robustBufferAccess, that an access it still issues out
 * of bounds does not fault.
 *
 * Inline uniform blocks are read from the descriptor set itself, not through
 * a buffer descriptor, and are left alone.
 */

bool panvk_per_arch(nir_lower_robust2)(
   nir_shader *nir, const struct vk_pipeline_robustness_state *rs);

#endif /* PAN_ARCH == 9 */

#endif /* PANVK_ROBUST2_H */
