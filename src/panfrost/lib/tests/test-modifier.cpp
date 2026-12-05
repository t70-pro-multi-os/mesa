/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#include "pan_afbc.h"
#include "pan_format.h"
#include "pan_image.h"

#include <gtest/gtest.h>

#define AFBC_32x8_SPLIT                                                        \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |                   \
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_SPLIT)
#define AFBC_32x8_SPLIT_YTR                                                    \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |                   \
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_SPLIT |    \
                           AFBC_FORMAT_MOD_YTR)
#define AFBC_16x16_YTR                                                         \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |                  \
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR)
#define AFBC_16x16                                                             \
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |                  \
                           AFBC_FORMAT_MOD_SPARSE)

/* GPU_ID registers as the kernel reports them, AFBC_FEATURES = 0. */
static struct pan_kmod_dev_props
props_of(uint32_t prod_id)
{
   struct pan_kmod_dev_props props = {};

   props.gpu_id = (uint64_t)prod_id << 16;
   return props;
}

TEST(Modifier, SuperblockFitsMaxTile)
{
   /* 16x16 tiles up to v9, 32x32 on v10 and v11, 64x64 from v12. */
   EXPECT_FALSE(pan_afbc_superblock_fits_max_tile(7, AFBC_32x8_SPLIT));
   EXPECT_FALSE(pan_afbc_superblock_fits_max_tile(9, AFBC_32x8_SPLIT));
   EXPECT_TRUE(pan_afbc_superblock_fits_max_tile(9, AFBC_16x16));
   EXPECT_TRUE(pan_afbc_superblock_fits_max_tile(10, AFBC_32x8_SPLIT));
   EXPECT_TRUE(pan_afbc_superblock_fits_max_tile(12, AFBC_32x8_SPLIT_YTR));
}

/* A compositor offers the 32x8 and 16x16 layouts it can sample from, in its
 * own order. */
static const uint64_t wayland_list[] = {
   DRM_FORMAT_MOD_LINEAR, AFBC_16x16, AFBC_32x8_SPLIT, AFBC_16x16_YTR,
   AFBC_32x8_SPLIT_YTR,
};

TEST(Modifier, OfferedListRenderTargetV9)
{
   struct pan_kmod_dev_props g57 = props_of(0x9093);

   /* A window buffer that is not scanned out takes a 16x16 layout. */
   EXPECT_EQ(pan_select_offered_modifier(&g57, PIPE_FORMAT_R8G8B8A8_UNORM,
                                         wayland_list,
                                         ARRAY_SIZE(wayland_list), true,
                                         false),
             AFBC_16x16_YTR);

   /* No YTR for BGRA (the usual Wayland ARGB8888). */
   uint64_t bgra = pan_select_offered_modifier(
      &g57, PIPE_FORMAT_B8G8R8A8_UNORM, wayland_list,
      ARRAY_SIZE(wayland_list), true, false);
   EXPECT_TRUE(drm_is_afbc(bgra));
   EXPECT_TRUE(pan_afbc_superblock_fits_max_tile(9, bgra));
   EXPECT_TRUE(
      pan_image_test_modifier_with_format(&g57, bgra,
                                          PIPE_FORMAT_B8G8R8A8_UNORM));

   /* Scanout buffers and buffers that are never rendered to keep the order
    * of PAN_SUPPORTED_MODIFIERS. */
   EXPECT_EQ(pan_select_offered_modifier(&g57, PIPE_FORMAT_R8G8B8A8_UNORM,
                                         wayland_list,
                                         ARRAY_SIZE(wayland_list), true, true),
             AFBC_32x8_SPLIT);
   EXPECT_EQ(pan_select_offered_modifier(&g57, PIPE_FORMAT_R8G8B8A8_UNORM,
                                         wayland_list,
                                         ARRAY_SIZE(wayland_list), false,
                                         false),
             AFBC_32x8_SPLIT);
}

TEST(Modifier, OfferedListOnlyWideAFBC)
{
   struct pan_kmod_dev_props g57 = props_of(0x9093);
   const uint64_t list[] = {DRM_FORMAT_MOD_LINEAR, AFBC_32x8_SPLIT};

   /* A list without a 16x16 layout keeps AFBC rather than going linear. */
   EXPECT_EQ(pan_select_offered_modifier(&g57, PIPE_FORMAT_R8G8B8A8_UNORM,
                                         list, ARRAY_SIZE(list), true, false),
             AFBC_32x8_SPLIT);
}

TEST(Modifier, OfferedListUnchangedV10)
{
   struct pan_kmod_dev_props g610 = props_of(0xa867);

   /* 32x8 superblocks fit in the 32x32 tiles of v10. */
   EXPECT_EQ(pan_select_offered_modifier(&g610, PIPE_FORMAT_R8G8B8A8_UNORM,
                                         wayland_list,
                                         ARRAY_SIZE(wayland_list), true,
                                         false),
             AFBC_32x8_SPLIT);
}

TEST(Modifier, OfferedListNoNativeModifier)
{
   struct pan_kmod_dev_props g57 = props_of(0x9093);
   const uint64_t list[] = {DRM_FORMAT_MOD_INVALID};

   EXPECT_EQ(pan_select_offered_modifier(&g57, PIPE_FORMAT_R8G8B8A8_UNORM,
                                         list, ARRAY_SIZE(list), true, false),
             DRM_FORMAT_MOD_INVALID);
}
