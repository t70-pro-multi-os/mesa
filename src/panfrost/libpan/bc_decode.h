/*
 * Copyright © 2026 lexia lim
 * Copyright © 2014 Intel Corporation
 * SPDX-License-Identifier: MIT
 */

/*
 * Decoders of the BC1 to BC7 block-compressed formats, shared by the GPU
 * kernel that fills the decoded planes of emulated images (bc_decode.cl) and
 * the host side of VK_EXT_host_image_copy, so both produce the same texels.
 *
 * A block decodes to the format the hardware uses as interchange format for
 * the compressed one (pan_format.c): R8G8B8A8 for BC1, BC2, BC3 and BC7,
 * R16 for BC4, R16G16 for BC5 and R16G16B16A16_FLOAT for BC6H, all
 * little-endian. sRGB is not applied: the decoded plane is viewed with an sRGB
 * format when the image format is one. BC1 is always decoded with its
 * punch-through alpha; the views of the BC1_RGB formats swizzle alpha to one.
 *
 * The BC6H and BC7 decoders follow src/util/format/texcompress_bptc_tmp.h.
 * Their tables are in struct pan_bc_tables, which the GPU reads from memory:
 * the kernel gets a copy of pan_bc_tables_data (bc_decode_tables.h).
 */

#ifndef PAN_BC_DECODE_H
#define PAN_BC_DECODE_H

#include "compiler/libcl/libcl.h"

#ifndef __OPENCL_VERSION__
#include <stdbool.h>
#endif

#define PAN_BC1       1
#define PAN_BC2       2
#define PAN_BC3       3
#define PAN_BC4       4
#define PAN_BC5       5
#define PAN_BC6H      6
#define PAN_BC7       7
#define PAN_BC_KIND   0x7
/* BC4 and BC5 SNORM, BC6H SFLOAT. */
#define PAN_BC_SIGNED (1 << 3)

/* One bit field of the endpoints of a BC6H mode. endpoint == 0xff ends the
 * list. Bit 7 of n_bits says the field is stored with its bits reversed. */
struct pan_bc6h_field {
   uint8_t endpoint;
   uint8_t component;
   uint8_t offset;
   uint8_t n_bits;
};

struct pan_bc6h_mode {
   uint8_t reserved;
   uint8_t transformed_endpoints;
   uint8_t n_partition_bits;
   uint8_t n_endpoint_bits;
   uint8_t n_index_bits;
   uint8_t n_delta_bits[3];
   struct pan_bc6h_field fields[24];
};

struct pan_bc7_mode {
   uint8_t n_subsets;
   uint8_t n_partition_bits;
   uint8_t has_rotation_bits;
   uint8_t has_index_selection_bit;
   uint8_t n_color_bits;
   uint8_t n_alpha_bits;
   uint8_t has_endpoint_pbits;
   uint8_t has_shared_pbits;
   uint8_t n_index_bits;
   uint8_t n_secondary_index_bits;
};

/* Only 8- and 32-bit members, so the layout is the same for the CPU that
 * fills a copy and for the kernel that reads it. */
struct pan_bc_tables {
   /* Subset of each texel, 2 bits per texel, for the 64 partitions of the
    * two- and three-subset modes. */
   uint32_t partition2[64];
   uint32_t partition3[64];
   /* Anchor texel of the second subset of the two-subset partitions, and of
    * the second and third subsets of the three-subset partitions. */
   uint8_t anchor2[64];
   uint8_t anchor3_second[64];
   uint8_t anchor3_third[64];
   /* Interpolation weights out of 64, for 2-, 3- and 4-bit indices. */
   uint8_t weights2[4];
   uint8_t weights3[8];
   uint8_t weights4[16];
   struct pan_bc7_mode bc7_modes[8];
   /* Indexed by the 2- or 5-bit mode number, see pan_bc6h_decode(). */
   struct pan_bc6h_mode bc6h_modes[18];
};

static inline uint32_t
pan_bc_block_size_B(uint32_t fmt)
{
   uint32_t kind = fmt & PAN_BC_KIND;
   return (kind == PAN_BC1 || kind == PAN_BC4) ? 8 : 16;
}

static inline uint32_t
pan_bc_texel_size_B(uint32_t fmt)
{
   switch (fmt & PAN_BC_KIND) {
   case PAN_BC4:
      return 2;
   case PAN_BC6H:
      return 8;
   default:
      return 4;
   }
}

/* count bits of the block, starting at bit offset, count < 32. */
static inline uint32_t
pan_bc_bits(const uint32_t blk[4], uint32_t offset, uint32_t count)
{
   uint32_t word = offset / 32, shift = offset % 32;
   uint32_t v = blk[word] >> shift;

   if (shift + count > 32)
      v |= blk[word + 1] << (32 - shift);

   return v & ((1u << count) - 1);
}

static inline int32_t
pan_bc_sign_extend(uint32_t v, uint32_t width)
{
   uint32_t sign = 1u << (width - 1);

   v &= (sign << 1) - 1;
   return (int32_t)(v ^ sign) - (int32_t)sign;
}

static inline void
pan_bc_store32(GLOBAL uint8_t *dst, uint32_t v)
{
   *(GLOBAL uint32_t *)dst = v;
}

static inline void
pan_bc_store16(GLOBAL uint8_t *dst, uint32_t v)
{
   *(GLOBAL uint16_t *)dst = v;
}

/* RGB565 to R8G8B8A8, alpha one, bits replicated into the low bits. */
static inline uint32_t
pan_bc_unpack_565(uint32_t c)
{
   uint32_t r = (c >> 11) & 0x1f, g = (c >> 5) & 0x3f, b = c & 0x1f;

   r = (r << 3) | (r >> 2);
   g = (g << 2) | (g >> 4);
   b = (b << 3) | (b >> 2);

   return r | (g << 8) | (b << 16) | 0xff000000u;
}

/* (2 * a + b) / 3 on R, G and B, rounded down, alpha one. */
static inline uint32_t
pan_bc_mix_third(uint32_t a, uint32_t b)
{
   uint32_t out = 0xff000000u;

   for (uint32_t s = 0; s < 24; s += 8)
      out |= ((((a >> s) & 0xff) * 2 + ((b >> s) & 0xff)) / 3) << s;

   return out;
}

/* (a + b) / 2 on R, G and B, rounded down, alpha one. */
static inline uint32_t
pan_bc_mix_half(uint32_t a, uint32_t b)
{
   uint32_t out = 0xff000000u;

   for (uint32_t s = 0; s < 24; s += 8)
      out |= ((((a >> s) & 0xff) + ((b >> s) & 0xff)) / 2) << s;

   return out;
}

/* Color of index idx of a BC1 color block (the two words of it). BC2 and BC3
 * always use the four-color mode, BC1 only when color0 > color1; otherwise
 * index 3 is transparent black. */
static inline uint32_t
pan_bc1_color(uint32_t w0, bool always_four, uint32_t idx)
{
   uint32_t c0 = w0 & 0xffff, c1 = w0 >> 16;
   uint32_t rgba0 = pan_bc_unpack_565(c0), rgba1 = pan_bc_unpack_565(c1);

   switch (idx) {
   case 0:
      return rgba0;
   case 1:
      return rgba1;
   case 2:
      return (always_four || c0 > c1) ? pan_bc_mix_third(rgba0, rgba1)
                                      : pan_bc_mix_half(rgba0, rgba1);
   default:
      return (always_four || c0 > c1) ? pan_bc_mix_third(rgba1, rgba0) : 0;
   }
}

/* Value of index idx of a BC3 alpha block, 8 bits, rounded down. */
static inline uint32_t
pan_bc3_alpha(uint32_t a0, uint32_t a1, uint32_t idx)
{
   if (idx == 0)
      return a0;
   if (idx == 1)
      return a1;
   if (a0 > a1)
      return (a0 * (8 - idx) + a1 * (idx - 1)) / 7;
   if (idx == 6)
      return 0;
   if (idx == 7)
      return 255;
   return (a0 * (6 - idx) + a1 * (idx - 1)) / 5;
}

/* Value of index idx of a BC4 UNORM channel as 16-bit UNORM, rounded to
 * nearest. */
static inline uint32_t
pan_bc4_unorm(uint32_t r0, uint32_t r1, uint32_t idx)
{
   uint32_t num, den;

   if (idx == 0) {
      num = r0;
      den = 1;
   } else if (idx == 1) {
      num = r1;
      den = 1;
   } else if (r0 > r1) {
      num = r0 * (8 - idx) + r1 * (idx - 1);
      den = 7;
   } else if (idx == 6) {
      return 0;
   } else if (idx == 7) {
      return 0xffff;
   } else {
      num = r0 * (6 - idx) + r1 * (idx - 1);
      den = 5;
   }

   return (num * 0xffff + den * 255 / 2) / (den * 255);
}

/* Value of index idx of a BC4 SNORM channel as 16-bit SNORM, rounded to
 * nearest. The mode is chosen on the stored values, -128 counts as -127. */
static inline uint32_t
pan_bc4_snorm(int32_t r0, int32_t r1, uint32_t idx)
{
   int32_t e0 = MAX2(r0, -127), e1 = MAX2(r1, -127);
   int32_t num, den;

   if (idx == 0) {
      num = e0;
      den = 1;
   } else if (idx == 1) {
      num = e1;
      den = 1;
   } else if (r0 > r1) {
      num = e0 * (int32_t)(8 - idx) + e1 * (int32_t)(idx - 1);
      den = 7;
   } else if (idx == 6) {
      return (uint32_t)(-32767) & 0xffff;
   } else if (idx == 7) {
      return 32767;
   } else {
      num = e0 * (int32_t)(6 - idx) + e1 * (int32_t)(idx - 1);
      den = 5;
   }

   int32_t d = den * 127, n = num * 32767;
   int32_t v = n >= 0 ? (n + d / 2) / d : -((-n + d / 2) / d);

   return (uint32_t)v & 0xffff;
}

/* One BC4 channel block (two words) at texel t, 16 bits. */
static inline uint32_t
pan_bc4_texel(const uint32_t blk[4], uint32_t first_word, bool is_signed,
              uint32_t t)
{
   uint32_t idx = pan_bc_bits(blk, first_word * 32 + 16 + t * 3, 3);
   uint32_t w0 = blk[first_word];

   if (is_signed) {
      return pan_bc4_snorm(pan_bc_sign_extend(w0, 8),
                           pan_bc_sign_extend(w0 >> 8, 8), idx);
   } else {
      return pan_bc4_unorm(w0 & 0xff, (w0 >> 8) & 0xff, idx);
   }
}

static inline int32_t
pan_bc7_interpolate(GLOBAL const struct pan_bc_tables *t, int32_t a, int32_t b,
                    uint32_t index, uint32_t index_bits)
{
   int32_t weight = index_bits == 2   ? t->weights2[index]
                    : index_bits == 3 ? t->weights3[index]
                                      : t->weights4[index];

   return ((64 - weight) * a + weight * b + 32) >> 6;
}

static inline bool
pan_bc_is_anchor(GLOBAL const struct pan_bc_tables *t, uint32_t n_subsets,
                 uint32_t partition, uint32_t texel)
{
   if (texel == 0)
      return true;
   if (n_subsets == 2)
      return t->anchor2[partition] == texel;
   if (n_subsets == 3)
      return t->anchor3_second[partition] == texel ||
             t->anchor3_third[partition] == texel;
   return false;
}

static inline uint32_t
pan_bc_anchors_before(GLOBAL const struct pan_bc_tables *t, uint32_t n_subsets,
                      uint32_t partition, uint32_t texel)
{
   uint32_t count = 1;

   if (texel == 0)
      return 0;
   if (n_subsets == 2 && texel > t->anchor2[partition])
      count++;
   if (n_subsets == 3) {
      if (texel > t->anchor3_second[partition])
         count++;
      if (texel > t->anchor3_third[partition])
         count++;
   }

   return count;
}

static inline uint32_t
pan_bc7_expand(uint32_t v, uint32_t n_bits)
{
   return ((v << (8 - n_bits)) | (v >> (2 * n_bits - 8))) & 0xff;
}

static inline void
pan_bc7_decode(GLOBAL const struct pan_bc_tables *t, const uint32_t blk[4],
               GLOBAL uint8_t *dst, uint32_t dst_row_stride_B, uint32_t width,
               uint32_t height)
{
   uint32_t mode_num = 0;

   while (mode_num < 8 && !(blk[0] & (1u << mode_num)))
      mode_num++;

   /* Reserved mode: transparent black. */
   if (mode_num == 8) {
      for (uint32_t y = 0; y < height; y++) {
         for (uint32_t x = 0; x < width; x++)
            pan_bc_store32(dst + y * dst_row_stride_B + x * 4, 0);
      }
      return;
   }

   GLOBAL const struct pan_bc7_mode *mode = &t->bc7_modes[mode_num];
   uint32_t n_subsets = mode->n_subsets;
   uint32_t offset = mode_num + 1;

   uint32_t partition = pan_bc_bits(blk, offset, mode->n_partition_bits);
   offset += mode->n_partition_bits;

   uint32_t subsets = n_subsets == 2   ? t->partition2[partition]
                      : n_subsets == 3 ? t->partition3[partition]
                                       : 0;

   uint32_t rotation = 0;
   if (mode->has_rotation_bits) {
      rotation = pan_bc_bits(blk, offset, 2);
      offset += 2;
   }

   uint32_t index_selection = 0;
   if (mode->has_index_selection_bit) {
      index_selection = pan_bc_bits(blk, offset, 1);
      offset++;
   }

   uint32_t endpoints[6][4];
   uint32_t n_ep = n_subsets * 2;

   for (uint32_t c = 0; c < 3; c++) {
      for (uint32_t e = 0; e < n_ep; e++) {
         endpoints[e][c] = pan_bc_bits(blk, offset, mode->n_color_bits);
         offset += mode->n_color_bits;
      }
   }

   uint32_t n_components = 3;
   if (mode->n_alpha_bits > 0) {
      for (uint32_t e = 0; e < n_ep; e++) {
         endpoints[e][3] = pan_bc_bits(blk, offset, mode->n_alpha_bits);
         offset += mode->n_alpha_bits;
      }
      n_components = 4;
   } else {
      for (uint32_t e = 0; e < n_ep; e++)
         endpoints[e][3] = 255;
   }

   if (mode->has_endpoint_pbits) {
      for (uint32_t e = 0; e < n_ep; e++) {
         uint32_t pbit = pan_bc_bits(blk, offset, 1);
         offset++;

         for (uint32_t c = 0; c < n_components; c++)
            endpoints[e][c] = (endpoints[e][c] << 1) | pbit;
      }
   } else if (mode->has_shared_pbits) {
      for (uint32_t s = 0; s < n_subsets; s++) {
         uint32_t pbit = pan_bc_bits(blk, offset, 1);
         offset++;

         for (uint32_t e = s * 2; e < s * 2 + 2; e++) {
            for (uint32_t c = 0; c < n_components; c++)
               endpoints[e][c] = (endpoints[e][c] << 1) | pbit;
         }
      }
   }

   uint32_t pbits = mode->has_endpoint_pbits + mode->has_shared_pbits;
   for (uint32_t e = 0; e < n_ep; e++) {
      for (uint32_t c = 0; c < 3; c++)
         endpoints[e][c] =
            pan_bc7_expand(endpoints[e][c], mode->n_color_bits + pbits);

      if (mode->n_alpha_bits > 0)
         endpoints[e][3] =
            pan_bc7_expand(endpoints[e][3], mode->n_alpha_bits + pbits);
   }

   for (uint32_t y = 0; y < height; y++) {
      for (uint32_t x = 0; x < width; x++) {
         uint32_t texel = x + y * 4;
         uint32_t anchors =
            pan_bc_anchors_before(t, n_subsets, partition, texel);
         bool anchor = pan_bc_is_anchor(t, n_subsets, partition, texel);
         uint32_t subset = (subsets >> (texel * 2)) & 3;

         uint32_t secondary_offset =
            offset + 16 * mode->n_index_bits - n_subsets +
            mode->n_secondary_index_bits * texel - anchors;
         uint32_t primary_offset = offset + mode->n_index_bits * texel - anchors;

         uint32_t indices[2];
         indices[0] = pan_bc_bits(blk, primary_offset,
                                  mode->n_index_bits - (anchor ? 1 : 0));
         indices[1] = 0;
         if (mode->n_secondary_index_bits) {
            indices[1] =
               pan_bc_bits(blk, secondary_offset,
                           mode->n_secondary_index_bits - (anchor ? 1 : 0));
         }

         uint32_t color_index = indices[index_selection];
         uint32_t color_bits = index_selection ? mode->n_secondary_index_bits
                                               : mode->n_index_bits;

         /* Alpha uses the other index. */
         uint32_t alpha_index, alpha_bits;
         if (mode->n_secondary_index_bits && !index_selection) {
            alpha_index = indices[1];
            alpha_bits = mode->n_secondary_index_bits;
         } else {
            alpha_index = indices[0];
            alpha_bits = mode->n_index_bits;
         }

         uint32_t rgba[4];
         for (uint32_t c = 0; c < 3; c++) {
            rgba[c] = (uint32_t)pan_bc7_interpolate(
               t, endpoints[subset * 2][c], endpoints[subset * 2 + 1][c],
               color_index, color_bits);
         }
         rgba[3] = (uint32_t)pan_bc7_interpolate(
            t, endpoints[subset * 2][3], endpoints[subset * 2 + 1][3],
            alpha_index, alpha_bits);

         if (rotation) {
            uint32_t tmp = rgba[rotation - 1];
            rgba[rotation - 1] = rgba[3];
            rgba[3] = tmp;
         }

         pan_bc_store32(dst + y * dst_row_stride_B + x * 4,
                        rgba[0] | (rgba[1] << 8) | (rgba[2] << 16) |
                           (rgba[3] << 24));
      }
   }
}

static inline int32_t
pan_bc6h_unquantize(int32_t value, uint32_t n_bits, bool is_signed)
{
   if (is_signed) {
      if (n_bits >= 16 || value == 0)
         return value;

      bool sign = value < 0;
      if (sign)
         value = -value;

      if (value >= (1 << (n_bits - 1)) - 1)
         value = 0x7fff;
      else
         value = ((value << 15) + 0x4000) >> (n_bits - 1);

      return sign ? -value : value;
   } else {
      if (n_bits >= 15 || value == 0)
         return value;

      if (value == (1 << n_bits) - 1)
         return 0xffff;

      return ((value << 15) + 0x4000) >> (n_bits - 1);
   }
}

/* Half-float bits of an interpolated value. */
static inline uint32_t
pan_bc6h_finish(int32_t value, bool is_signed)
{
   if (!is_signed)
      return (value * 31 / 64) & 0xffff;
   if (value < 0)
      return ((-value * 31 / 32) | 0x8000) & 0xffff;
   return (value * 31 / 32) & 0xffff;
}

#define PAN_BC_HALF_ONE 0x3c00

static inline void
pan_bc6h_decode(GLOBAL const struct pan_bc_tables *t, const uint32_t blk[4],
                bool is_signed, GLOBAL uint8_t *dst, uint32_t dst_row_stride_B,
                uint32_t width, uint32_t height)
{
   uint32_t b0 = blk[0] & 0xff;
   uint32_t mode_num, offset;

   if (b0 & 0x2) {
      mode_num = (((b0 >> 1) & 0xe) | (b0 & 1)) + 2;
      offset = 5;
   } else {
      mode_num = b0 & 3;
      offset = 2;
   }

   GLOBAL const struct pan_bc6h_mode *mode = &t->bc6h_modes[mode_num];

   /* Reserved modes decode to opaque black. */
   if (mode->reserved) {
      for (uint32_t y = 0; y < height; y++) {
         for (uint32_t x = 0; x < width; x++) {
            GLOBAL uint8_t *texel = dst + y * dst_row_stride_B + x * 8;

            pan_bc_store32(texel, 0);
            pan_bc_store32(texel + 4, PAN_BC_HALF_ONE << 16);
         }
      }
      return;
   }

   int32_t endpoints[4][3];
   for (uint32_t e = 0; e < 4; e++) {
      for (uint32_t c = 0; c < 3; c++)
         endpoints[e][c] = 0;
   }

   for (uint32_t i = 0; i < 24 && mode->fields[i].endpoint != 0xff; i++) {
      GLOBAL const struct pan_bc6h_field *f = &mode->fields[i];
      uint32_t n_bits = f->n_bits & 0x7f;
      uint32_t value = pan_bc_bits(blk, offset, n_bits);
      offset += n_bits;

      if (f->n_bits & 0x80) {
         for (uint32_t b = 0; b < n_bits; b++) {
            if (value & (1u << b))
               endpoints[f->endpoint][f->component] |=
                  1 << ((n_bits - 1 - b) + f->offset);
         }
      } else {
         endpoints[f->endpoint][f->component] |= value << f->offset;
      }
   }

   uint32_t n_endpoints = mode->n_partition_bits ? 4 : 2;
   uint32_t n_endpoint_bits = mode->n_endpoint_bits;

   if (mode->transformed_endpoints) {
      for (uint32_t e = 1; e < n_endpoints; e++) {
         for (uint32_t c = 0; c < 3; c++) {
            int32_t delta =
               pan_bc_sign_extend(endpoints[e][c], mode->n_delta_bits[c]);
            endpoints[e][c] =
               (endpoints[0][c] + delta) & ((1 << n_endpoint_bits) - 1);
         }
      }
   }

   for (uint32_t e = 0; e < n_endpoints; e++) {
      for (uint32_t c = 0; c < 3; c++) {
         int32_t v = endpoints[e][c];

         if (is_signed)
            v = pan_bc_sign_extend(v, n_endpoint_bits);

         endpoints[e][c] = pan_bc6h_unquantize(v, n_endpoint_bits, is_signed);
      }
   }

   uint32_t partition = 0, subsets = 0, n_subsets = 1;
   if (mode->n_partition_bits) {
      partition = pan_bc_bits(blk, offset, mode->n_partition_bits);
      offset += mode->n_partition_bits;
      subsets = t->partition2[partition];
      n_subsets = 2;
   }

   for (uint32_t y = 0; y < height; y++) {
      for (uint32_t x = 0; x < width; x++) {
         uint32_t texel = x + y * 4;
         uint32_t anchors =
            pan_bc_anchors_before(t, n_subsets, partition, texel);
         bool anchor = pan_bc_is_anchor(t, n_subsets, partition, texel);
         uint32_t subset = (subsets >> (texel * 2)) & 3;
         uint32_t index =
            pan_bc_bits(blk, offset + mode->n_index_bits * texel - anchors,
                        mode->n_index_bits - (anchor ? 1 : 0));

         uint32_t rgb[3];
         for (uint32_t c = 0; c < 3; c++) {
            int32_t v = pan_bc7_interpolate(t, endpoints[subset * 2][c],
                                            endpoints[subset * 2 + 1][c],
                                            index, mode->n_index_bits);
            rgb[c] = pan_bc6h_finish(v, is_signed);
         }

         GLOBAL uint8_t *out = dst + y * dst_row_stride_B + x * 8;
         pan_bc_store32(out, rgb[0] | (rgb[1] << 16));
         pan_bc_store32(out + 4, rgb[2] | (PAN_BC_HALF_ONE << 16));
      }
   }
}

/*
 * Decodes the 4x4 block blk (two words for BC1 and BC4, four otherwise) into
 * dst, the decoded texel of its top-left corner, writing the texels of the
 * width x height top-left part of the block (smaller than 4x4 at the right
 * and bottom edges of a mip level).
 */
static inline void
pan_bc_decode_block(GLOBAL const struct pan_bc_tables *t, const uint32_t blk[4],
                    uint32_t fmt, GLOBAL uint8_t *dst,
                    uint32_t dst_row_stride_B, uint32_t width, uint32_t height)
{
   bool is_signed = fmt & PAN_BC_SIGNED;

   switch (fmt & PAN_BC_KIND) {
   case PAN_BC6H:
      pan_bc6h_decode(t, blk, is_signed, dst, dst_row_stride_B, width, height);
      return;
   case PAN_BC7:
      pan_bc7_decode(t, blk, dst, dst_row_stride_B, width, height);
      return;
   default:
      break;
   }

   for (uint32_t y = 0; y < height; y++) {
      for (uint32_t x = 0; x < width; x++) {
         uint32_t texel = x + y * 4;
         GLOBAL uint8_t *out = dst + y * dst_row_stride_B;

         switch (fmt & PAN_BC_KIND) {
         case PAN_BC1:
            pan_bc_store32(out + x * 4,
                           pan_bc1_color(blk[0], false,
                                         (blk[1] >> (texel * 2)) & 3));
            break;
         case PAN_BC2: {
            uint32_t a = (blk[texel / 8] >> ((texel % 8) * 4)) & 0xf;
            uint32_t rgb = pan_bc1_color(blk[2], true,
                                         (blk[3] >> (texel * 2)) & 3);
            pan_bc_store32(out + x * 4, (rgb & 0xffffff) | ((a * 17) << 24));
            break;
         }
         case PAN_BC3: {
            uint32_t a =
               pan_bc3_alpha(blk[0] & 0xff, (blk[0] >> 8) & 0xff,
                             pan_bc_bits(blk, 16 + texel * 3, 3));
            uint32_t rgb = pan_bc1_color(blk[2], true,
                                         (blk[3] >> (texel * 2)) & 3);
            pan_bc_store32(out + x * 4, (rgb & 0xffffff) | (a << 24));
            break;
         }
         case PAN_BC4:
            pan_bc_store16(out + x * 2,
                           pan_bc4_texel(blk, 0, is_signed, texel));
            break;
         case PAN_BC5:
            pan_bc_store32(out + x * 4,
                           pan_bc4_texel(blk, 0, is_signed, texel) |
                              (pan_bc4_texel(blk, 2, is_signed, texel) << 16));
            break;
         default:
            break;
         }
      }
   }
}

#endif /* PAN_BC_DECODE_H */
