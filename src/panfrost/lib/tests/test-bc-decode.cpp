/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

/*
 * Checks the BC decoders of libpan/bc_decode.h against the CPU decoders of
 * src/util/format on pseudo-random blocks. Blocks of every BC7 and BC6H mode
 * come out of random data with the mode bits forced.
 */

#include "bc_decode_tables.h"

#include "util/format/u_format.h"
#include "util/half_float.h"

#include <gtest/gtest.h>

#include <cmath>

namespace {

struct rng {
   uint64_t state = 0x9e3779b97f4a7c15ull;

   uint32_t next()
   {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      return (uint32_t)(state >> 16);
   }
};

void
random_block(rng &r, uint32_t blk[4])
{
   for (unsigned i = 0; i < 4; i++)
      blk[i] = r.next();
}

/* Decode one block with bc_decode.h, full 4x4. */
void
decode(const uint32_t blk[4], uint32_t fmt, uint8_t *texels)
{
   pan_bc_decode_block(&pan_bc_tables_data, blk, fmt, texels,
                       4 * pan_bc_texel_size_B(fmt), 4, 4);
}

void
check_rgba8(enum pipe_format pformat, uint32_t fmt, bool rgb_only,
            void (*shape)(rng &, uint32_t[4], unsigned), unsigned variants)
{
   const struct util_format_unpack_description *unpack =
      util_format_unpack_description(pformat);
   rng r;

   for (unsigned i = 0; i < 4096; i++) {
      uint32_t blk[4];
      random_block(r, blk);
      if (shape)
         shape(r, blk, i % variants);

      uint8_t ours[16 * 4], ref[16 * 4];
      decode(blk, fmt, ours);
      unpack->unpack_rgba_8unorm_rect(ref, 16, (const uint8_t *)blk,
                                 pan_bc_block_size_B(fmt), 4, 4);

      for (unsigned t = 0; t < 16; t++) {
         for (unsigned c = 0; c < (rgb_only ? 3 : 4); c++) {
            ASSERT_EQ(ours[t * 4 + c], ref[t * 4 + c])
               << "block " << i << " texel " << t << " component " << c;
         }
      }
   }
}

void
check_rg16(enum pipe_format pformat, uint32_t fmt, unsigned channels)
{
   const struct util_format_unpack_description *unpack =
      util_format_unpack_description(pformat);
   bool is_signed = fmt & PAN_BC_SIGNED;
   rng r;

   for (unsigned i = 0; i < 4096; i++) {
      uint32_t blk[4];
      random_block(r, blk);

      uint8_t ours[16 * 4];
      float ref[16 * 4];
      decode(blk, fmt, ours);
      unpack->unpack_rgba_rect(ref, 16 * sizeof(float), (const uint8_t *)blk,
                          pan_bc_block_size_B(fmt), 4, 4);

      for (unsigned t = 0; t < 16; t++) {
         for (unsigned c = 0; c < channels; c++) {
            uint16_t raw;
            memcpy(&raw, ours + (t * channels + c) * 2, 2);

            /* util/format rounds the interpolated value down to 8 bits, and
             * interpolates the -128 endpoint of SNORM as is. */
            float v = is_signed ? MAX2((int16_t)raw / 32767.0f, -1.0f)
                                : raw / 65535.0f;
            ASSERT_NEAR(v, ref[t * 4 + c],
                        is_signed ? 2.01f / 127 : 1.01f / 255)
               << "block " << i << " texel " << t << " component " << c;
         }
      }
   }
}

/* Forces the BC7 mode: mode m is the lowest set bit of the first byte, no
 * bit set is the reserved mode (m = 8). */
void
shape_bc7(rng &r, uint32_t blk[4], unsigned mode)
{
   if (mode == 8) {
      blk[0] &= ~0xffu;
      return;
   }

   blk[0] = (blk[0] & ~0xffu) | (((blk[0] & 0xff) << (mode + 1)) & 0xff) |
            (1u << mode);
}

const uint8_t bc6h_mode_bits[] = {
   0x00, 0x01, 0x02, 0x06, 0x0a, 0x0e, 0x12, 0x16, 0x1a, 0x1e,
   0x03, 0x07, 0x0b, 0x0f, 0x13, 0x17, 0x1b, 0x1f,
};

void
shape_bc6h(uint32_t blk[4], unsigned mode)
{
   uint8_t bits = bc6h_mode_bits[mode];
   uint32_t mask = bits <= 1 ? 0x3 : 0x1f;

   blk[0] = (blk[0] & ~mask) | bits;
}

void
check_bc6h(enum pipe_format pformat, uint32_t fmt)
{
   const struct util_format_unpack_description *unpack =
      util_format_unpack_description(pformat);
   rng r;

   for (unsigned i = 0; i < 4096; i++) {
      uint32_t blk[4];
      random_block(r, blk);
      shape_bc6h(blk, i % ARRAY_SIZE(bc6h_mode_bits));

      uint8_t ours[16 * 8];
      float ref[16 * 4];
      decode(blk, fmt, ours);
      unpack->unpack_rgba_rect(ref, 16 * sizeof(float), (const uint8_t *)blk, 16,
                          4, 4);

      for (unsigned t = 0; t < 16; t++) {
         for (unsigned c = 0; c < 4; c++) {
            uint16_t raw;
            memcpy(&raw, ours + t * 8 + c * 2, 2);

            float v = _mesa_half_to_float(raw);
            if (std::isnan(ref[t * 4 + c])) {
               ASSERT_TRUE(std::isnan(v));
            } else {
               ASSERT_EQ(v, ref[t * 4 + c])
                  << "block " << i << " texel " << t << " component " << c;
            }
         }
      }
   }
}

} /* namespace */

TEST(BCDecode, BC1)
{
   check_rgba8(PIPE_FORMAT_DXT1_RGBA, PAN_BC1, false, NULL, 1);
}

TEST(BCDecode, BC2)
{
   check_rgba8(PIPE_FORMAT_DXT3_RGBA, PAN_BC2, false, NULL, 1);
}

TEST(BCDecode, BC3)
{
   check_rgba8(PIPE_FORMAT_DXT5_RGBA, PAN_BC3, false, NULL, 1);
}

TEST(BCDecode, BC4)
{
   check_rg16(PIPE_FORMAT_RGTC1_UNORM, PAN_BC4, 1);
   check_rg16(PIPE_FORMAT_RGTC1_SNORM, PAN_BC4 | PAN_BC_SIGNED, 1);
}

TEST(BCDecode, BC5)
{
   check_rg16(PIPE_FORMAT_RGTC2_UNORM, PAN_BC5, 2);
   check_rg16(PIPE_FORMAT_RGTC2_SNORM, PAN_BC5 | PAN_BC_SIGNED, 2);
}

TEST(BCDecode, BC6H)
{
   check_bc6h(PIPE_FORMAT_BPTC_RGB_UFLOAT, PAN_BC6H);
   check_bc6h(PIPE_FORMAT_BPTC_RGB_FLOAT, PAN_BC6H | PAN_BC_SIGNED);
}

TEST(BCDecode, BC7)
{
   check_rgba8(PIPE_FORMAT_BPTC_RGBA_UNORM, PAN_BC7, false, shape_bc7, 9);
}

/* Partial blocks only write the texels inside the given size. */
TEST(BCDecode, PartialBlock)
{
   rng r;
   uint32_t blk[4];
   random_block(r, blk);

   uint8_t texels[16 * 4];
   memset(texels, 0xab, sizeof(texels));
   pan_bc_decode_block(&pan_bc_tables_data, blk, PAN_BC7, texels, 16, 3, 2);

   for (unsigned y = 0; y < 4; y++) {
      for (unsigned x = 0; x < 4; x++) {
         if (x < 3 && y < 2)
            continue;
         for (unsigned c = 0; c < 4; c++)
            ASSERT_EQ(texels[y * 16 + x * 4 + c], 0xab);
      }
   }
}
