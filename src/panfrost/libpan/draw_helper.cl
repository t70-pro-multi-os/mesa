/*
 * Copyright 2025 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "compiler/libcl/libcl.h"
#include "compiler/libcl/libcl_vk.h"
#include "compiler/shader_enums.h"
#include "genxml/gen_macros.h"
#include "lib/pan_encoder.h"
#include "poly/cl/restart.h"
#include "draw_helper.h"
#include "jm_patch.h"
#include "jm_robust_index.h"
#include "poly/geometry.h"

#if PAN_ARCH >= 10

/* Subgroup size is always 16 on v10+ */
#define SUBGROUP_SIZE 16

KERNEL(SUBGROUP_SIZE * SUBGROUP_SIZE)
panlib_update_prims_generated_query_restart(
   global atomic_uint *prims_generated, uint64_t index_buffer,
   uint32_t index_buffer_size_el, uint32_t cmd_stride,
   constant VkDrawIndexedIndirectCommand *cmd, uint32_t view_count,
   uint32_t compact_prim__11, uint32_t index_bytes_log2__3)
{
   assert(get_sub_group_size() == SUBGROUP_SIZE);

   enum mesa_prim prim = poly_uncompact_prim(compact_prim__11);
   uint32_t index_bytes = 1 << index_bytes_log2__3;
   uint32_t restart_index = (1 << (index_bytes * 8)) - 1;

   uint32_t tid = cl_local_id.x;
   uint32_t draw_id = cl_group_id.x;

   cmd = (constant VkDrawIndexedIndirectCommand *)
      ((uintptr_t) cmd + cmd_stride * draw_id);

   POLY_DECL_UNROLL_RESTART_SCRATCH(scratch, SUBGROUP_SIZE * SUBGROUP_SIZE);
   uint32_t prims_per_instance = poly_count_restart_prims(
      (constant uint32_t *) cmd, index_buffer, index_buffer_size_el,
      index_bytes, restart_index, prim, scratch);

   if (tid == 0)
      atomic_fetch_add(prims_generated,
                       prims_per_instance * cmd->instanceCount * view_count);
}

KERNEL(1)
panlib_update_prims_generated_query_indirect(
   global uint32_t *prims_generated, global uint32_t *draw_count_buffer,
   uint32_t max_draw_count, uint32_t cmd_stride, constant uint32_t *cmd,
   uint32_t view_count, uint32_t compact_prim__11)
{
   enum mesa_prim prim = poly_uncompact_prim(compact_prim__11);
   uint32_t draw_count = draw_count_buffer ?
      min(*draw_count_buffer, max_draw_count) : max_draw_count;

   for (uint32_t draw_id = 0; draw_id < draw_count; draw_id++) {
      /* cmd may be either VkDrawnIndirectCommand or
       * VkDrawIndexedIndirectCommand. In both cases the vertex/index count is
       * the first field, and the instance count is the second */
      uint32_t vertex_count = cmd[0];
      uint32_t instance_count = cmd[1];

      uint32_t prims_per_instance =
         u_decomposed_prims_for_vertices(prim, vertex_count);
      *prims_generated += prims_per_instance * instance_count;

      cmd = (constant uint32_t *) ((uintptr_t) cmd + cmd_stride);
   }
}

#elif PAN_ARCH < 9

struct panlib_draw_info {
   struct {
      uint32_t size;
      uint32_t offset;
   } index;

   struct {
      int32_t raw_offset;
      int32_t base;
      uint32_t count;
   } vertex;

   struct {
      int32_t base;
      uint32_t count;
   } instance;

   struct {
      global struct mali_attribute_buffer_packed *descs;
      global struct libpan_draw_helper_varying_buf_info *info;
   } varying_bufs;

   struct {
      global struct mali_attribute_buffer_packed *descs;
      global struct libpan_draw_helper_attrib_buf_info *infos;
      uint32_t valid;
   } attrib_bufs;

   struct {
      global struct mali_attribute_packed *descs;
      global struct libpan_draw_helper_attrib_info *infos;
      uint32_t valid;
   } attribs;

   global uint8_t *idvs_job;
   global uint8_t *vertex_job;
   global uint8_t *tiler_job;

   uint32_t vertex_range;
   uint32_t padded_vertex_count;
   uint8_t primitive_vertex_count;
   global uint8_t *indices;

   uint64_t position;
   uint64_t psiz;

   global struct poly_heap *heap;
};

static void
panlib_patch_draw_vertex_dcd(struct panlib_draw_info *draw)
{
   global struct mali_invocation_packed *vertex_invocation;
   global struct mali_draw_packed *vertex_dcd;

   if (draw->idvs_job != NULL) {
      vertex_invocation =
         (global struct mali_invocation_packed *)(draw->idvs_job +
                                                  pan_section_offset(
                                                     INDEXED_VERTEX_JOB,
                                                     INVOCATION));
      vertex_dcd = (global struct mali_draw_packed *)(draw->idvs_job +
                                                      pan_section_offset(
                                                         INDEXED_VERTEX_JOB,
                                                         VERTEX_DRAW));
   } else {
      vertex_invocation =
         (global struct mali_invocation_packed *)(draw->vertex_job +
                                                  pan_section_offset(
                                                     COMPUTE_JOB, INVOCATION));
      vertex_dcd = (global struct mali_draw_packed *)(draw->vertex_job +
                                                      pan_section_offset(
                                                         COMPUTE_JOB, DRAW));
   }

   /* Patch the number of invocations on the vertex job */
   pan_pack_work_groups_compute(vertex_invocation, 1, draw->vertex_range,
                                draw->instance.count, 1, 1, 1, true, false);

   /* Patch the draw descriptor */
   pan_unpack(vertex_dcd, DRAW, unpacked_vertex_dcd)
      ;
   pan_pack(vertex_dcd, DRAW, cfg) {
      memcpy(&cfg, &unpacked_vertex_dcd, sizeof(cfg));
      cfg.offset_start = draw->vertex.raw_offset;
      cfg.instance_size =
         draw->instance.count > 1 ? draw->padded_vertex_count : 1;
   }
}

static void
panlib_patch_draw_tiler_dcd(struct panlib_draw_info *draw)
{
   /* No tiler job, nothing to do here */
   if (draw->idvs_job == NULL && draw->tiler_job == NULL)
      return;

   global struct mali_draw_packed *tiler_dcd;
   global struct mali_primitive_packed *tiler_primitive;
   global struct mali_primitive_size_packed *tiler_primsz;

   if (draw->idvs_job != NULL) {
      tiler_dcd = (global struct mali_draw_packed *)(draw->idvs_job +
                                                     pan_section_offset(
                                                        INDEXED_VERTEX_JOB,
                                                        FRAGMENT_DRAW));
      tiler_primitive =
         (global struct mali_primitive_packed *)(draw->idvs_job +
                                                 pan_section_offset(
                                                    INDEXED_VERTEX_JOB,
                                                    PRIMITIVE));
      tiler_primsz =
         (global struct mali_primitive_size_packed *)(draw->idvs_job +
                                                      pan_section_offset(
                                                         INDEXED_VERTEX_JOB,
                                                         PRIMITIVE_SIZE));
   } else {
      global struct mali_invocation_packed *vertex_invocation =
         (global struct mali_invocation_packed *)(draw->vertex_job +
                                                  pan_section_offset(
                                                     COMPUTE_JOB, INVOCATION));
      global struct mali_invocation_packed *tiler_invocation =
         (global struct mali_invocation_packed *)(draw->tiler_job +
                                                  pan_section_offset(
                                                     TILER_JOB, INVOCATION));
      /* Patch the tiler job invocation if present (identical to the vertex
       * invocations) */
      memcpy(tiler_invocation, vertex_invocation, pan_size(INVOCATION));

      tiler_dcd = (global struct mali_draw_packed *)(draw->tiler_job +
                                                     pan_section_offset(
                                                        TILER_JOB, DRAW));
      tiler_primitive =
         (global struct mali_primitive_packed *)(draw->tiler_job +
                                                 pan_section_offset(TILER_JOB,
                                                                    PRIMITIVE));
      tiler_primsz =
         (global struct mali_primitive_size_packed *)(draw->tiler_job +
                                                      pan_section_offset(
                                                         TILER_JOB,
                                                         PRIMITIVE_SIZE));
   }

   /* Patch the attribute start offset */
   pan_unpack(tiler_dcd, DRAW, unpacked_tiler_dcd)
      ;
   pan_pack(tiler_dcd, DRAW, cfg) {
      memcpy(&cfg, &unpacked_tiler_dcd, sizeof(cfg));
      cfg.position = draw->position;
      cfg.offset_start = draw->vertex.raw_offset;
      cfg.instance_size =
         draw->instance.count > 1 ? draw->padded_vertex_count : 1;
      uint32_t primitives_per_instance =
         DIV_ROUND_UP(draw->padded_vertex_count, draw->primitive_vertex_count);
      cfg.instance_primitive_size =
         pan_padded_vertex_count(primitives_per_instance);
   }

   /* Patch the primitive vertex offset to take offset_start into account in
    * case of indexed draw */
   pan_unpack(tiler_primitive, PRIMITIVE, unpacked_tiler_primitive)
      ;

   pan_pack(tiler_primitive, PRIMITIVE, cfg) {
      memcpy(&cfg, &unpacked_tiler_primitive, sizeof(cfg));
      cfg.index_count = draw->vertex.count;

      if (draw->index.size) {
         cfg.indices =
            (uint64_t)draw->indices + draw->index.offset * draw->index.size;
         cfg.base_vertex_offset =
            (int64_t)draw->vertex.base - draw->vertex.raw_offset;
      }
   }

   /* In case we have a point size, we need to patch the descriptor there */
   if (unpacked_tiler_primitive.point_size_array_format !=
       MALI_POINT_SIZE_ARRAY_FORMAT_NONE) {
      pan_pack(tiler_primsz, PRIMITIVE_SIZE, cfg) {
         cfg.size_array = draw->psiz;
      }
   }
}

static void
panlib_patch_varying_bufs(struct panlib_draw_info *draw)
{
   uint32_t vertex_count = draw->padded_vertex_count * draw->instance.count;

   for (uint32_t i = 0; i < PANLIB_VARY_BUF_MAX; i++) {
      global struct mali_attribute_buffer_packed *desc =
         &draw->varying_bufs.descs[i];
      pan_unpack(desc, ATTRIBUTE_BUFFER, unpacked_desc)
         ;

      pan_pack(desc, ATTRIBUTE_BUFFER, cfg) {
         memcpy(&cfg, &unpacked_desc, sizeof(cfg));
         cfg.size = vertex_count * cfg.stride;
         cfg.pointer = (uint64_t) poly_heap_alloc(draw->heap, cfg.size, 64);

         if (i == PANLIB_VARY_BUF_POSITION)
            draw->position = cfg.pointer;
         else if (i == PANLIB_VARY_BUF_PSIZ)
            draw->psiz = cfg.pointer;
      }
   }
}

static void
panlib_patch_attrib_buf(struct panlib_draw_info *draw,
                        global struct mali_attribute_buffer_packed *desc,
                        struct libpan_draw_helper_attrib_buf_info info)
{
   uint32_t divisor = draw->padded_vertex_count * info.divisor;
   global struct mali_attribute_buffer_continuation_npot_packed *desc_ext =
      (global struct mali_attribute_buffer_continuation_npot_packed *)&desc[1];

   /* We are effectively recreating the attribute buffer descriptors. The only
    * trustworthy infos in the descriptor are the pointer and size */
   pan_unpack(desc, ATTRIBUTE_BUFFER, unpacked_desc)
      ;

   if (draw->instance.count <= 1) {
      pan_pack(desc, ATTRIBUTE_BUFFER, cfg) {
         cfg.type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.stride = info.per_instance ? 0 : info.stride;
         cfg.pointer = unpacked_desc.pointer;
         cfg.size = unpacked_desc.size;
      }
   } else if (!info.per_instance) {
      pan_pack(desc, ATTRIBUTE_BUFFER, cfg) {
         cfg.type = MALI_ATTRIBUTE_TYPE_1D_MODULUS;
         cfg.divisor = draw->padded_vertex_count;
         cfg.stride = info.stride;
         cfg.pointer = unpacked_desc.pointer;
         cfg.size = unpacked_desc.size;
      }
   } else if (!divisor) {
      /* instance_divisor == 0 means all instances share the same value.
       * Make it a 1D array with a zero stride.
       */
      pan_pack(desc, ATTRIBUTE_BUFFER, cfg) {
         cfg.type = MALI_ATTRIBUTE_TYPE_1D;
         cfg.stride = 0;
         cfg.pointer = unpacked_desc.pointer;
         cfg.size = unpacked_desc.size;
      }
   } else if (util_is_power_of_two_or_zero(divisor)) {
      pan_pack(desc, ATTRIBUTE_BUFFER, cfg) {
         cfg.type = MALI_ATTRIBUTE_TYPE_1D_POT_DIVISOR;
         cfg.stride = info.stride;
         cfg.pointer = unpacked_desc.pointer;
         cfg.size = unpacked_desc.size;
         cfg.divisor_r = __builtin_ctz(divisor);
      }
   } else {
      uint32_t divisor_r = 0, divisor_e = 0;
      uint32_t divisor_d =
         pan_compute_npot_divisor(divisor, &divisor_r, &divisor_e);
      pan_pack(desc, ATTRIBUTE_BUFFER, cfg) {
         cfg.type = MALI_ATTRIBUTE_TYPE_1D_NPOT_DIVISOR;
         cfg.stride = info.stride;
         cfg.pointer = unpacked_desc.pointer;
         cfg.size = unpacked_desc.size;
         cfg.divisor_r = divisor_r;
         cfg.divisor_e = divisor_e;
      }

      pan_pack(desc_ext, ATTRIBUTE_BUFFER_CONTINUATION_NPOT, cfg) {
         cfg.type = MALI_ATTRIBUTE_TYPE_CONTINUATION;
         cfg.divisor_numerator = divisor_d;
         cfg.divisor = info.divisor;
      }

      return;
   }

   /* If the buffer extension wasn't used, memset(0) */
   for (uint32_t i = 0; i < pan_size(ATTRIBUTE_BUFFER) / 4; i++)
      desc_ext->opaque[i] = 0;
}

static void
panlib_patch_attrib(struct panlib_draw_info *draw,
                    global struct mali_attribute_packed *desc,
                    struct libpan_draw_helper_attrib_info info)
{
   /* We are effectively recreating the attribute descriptors. The only
    * trustworthy infos in the descriptor are the buffer index and format */
   pan_unpack(desc, ATTRIBUTE, unpacked_desc)
      ;

   pan_pack(desc, ATTRIBUTE, cfg) {
      cfg.buffer_index = unpacked_desc.buffer_index;
      cfg.offset = info.base_offset + draw->instance.base * info.stride;
      cfg.offset_enable = true;
      cfg.format = unpacked_desc.format;
   }
}

static void
panlib_patch_job_type_header(global struct mali_job_header_packed *desc,
                             enum mali_job_type job_type)
{
   if (desc == NULL)
      return;

   pan_unpack(desc, JOB_HEADER, unpacked_desc)
      ;

   pan_pack(desc, JOB_HEADER, cfg) {
      memcpy(&cfg, &unpacked_desc, sizeof(cfg));
      cfg.type = job_type;
   }
}

static void
panlib_patch_draw(struct panlib_draw_info *draw)
{
   /* First of all, we need to ensure each jobs have the proper header */
   bool is_null_job = draw->vertex_range == 0 || draw->instance.count == 0;

   if (draw->idvs_job != NULL) {
      panlib_patch_job_type_header(
         (global struct mali_job_header_packed *)draw->idvs_job,
         is_null_job ? MALI_JOB_TYPE_NULL : MALI_JOB_TYPE_INDEXED_VERTEX);
   } else {
      panlib_patch_job_type_header(
         (global struct mali_job_header_packed *)draw->vertex_job,
         is_null_job ? MALI_JOB_TYPE_NULL : MALI_JOB_TYPE_VERTEX);
      panlib_patch_job_type_header(
         (global struct mali_job_header_packed *)draw->tiler_job,
         is_null_job ? MALI_JOB_TYPE_NULL : MALI_JOB_TYPE_TILER);
   }

   /* In case there is nothing to draw, let's just bail out. */
   if (is_null_job)
      return;

   /* Next we patch varying buffer descriptors and collect position and point
    * size varying addresses */
   panlib_patch_varying_bufs(draw);

   /* Patch the vertex draw and invocation descriptors */
   panlib_patch_draw_vertex_dcd(draw);

   /* Patch the tiler descriptors if present */
   panlib_patch_draw_tiler_dcd(draw);

   /* Finally, patch attribute descriptors */
   uint32_t num_vbs = util_last_bit(draw->attrib_bufs.valid);
   for (uint32_t i = 0; i < num_vbs; i++) {
      if (draw->attrib_bufs.valid & BITFIELD_BIT(i))
         panlib_patch_attrib_buf(draw, &draw->attrib_bufs.descs[i * 2],
                                 draw->attrib_bufs.infos[i]);
   }

   uint32_t num_vs_attribs = util_last_bit(draw->attribs.valid);
   for (uint32_t i = 0; i < num_vs_attribs; i++) {
      if (draw->attribs.valid & BITFIELD_BIT(i))
         panlib_patch_attrib(draw, &draw->attribs.descs[i],
                             draw->attribs.infos[i]);
   }
}

static uint32_t
padded_vertex_count(uint32_t vertex_count, uint32_t instance_count, bool idvs)
{
   if (instance_count == 1)
      return vertex_count;

   /* Index-Driven Vertex Shading requires different instances to
    * have different cache lines for position results. Each vertex
    * position is 16 bytes and the Mali cache line is 64 bytes, so
    * the instance count must be aligned to 4 vertices.
    */
   if (idvs)
      vertex_count = ALIGN_POT(vertex_count, 4);

   return pan_padded_vertex_count(vertex_count);
}

/* Argument ordering choosen to avoid any padding */

KERNEL(1)
panlib_draw_indirect_helper(
   global VkDrawIndirectCommand *cmd,
   global struct poly_heap *heap,
   global struct mali_attribute_buffer_packed *varying_bufs_descs,
   global struct mali_attribute_buffer_packed *attrib_bufs_descs,
   global struct libpan_draw_helper_attrib_buf_info *attrib_bufs_infos,
   uint32_t attrib_bufs_valid, uint32_t attribs_valid,
   global struct mali_attribute_packed *attribs_descs,
   global struct libpan_draw_helper_attrib_info *attribs_infos,
   global uint32_t *first_vertex_sysval, global uint32_t *first_instance_sysval,
   global uint32_t *raw_vertex_offset_sysval, global uint8_t *idvs_job,
   global uint8_t *vertex_job, global uint8_t *tiler_job,
   uint32_t primitive_vertex_count)
{
   const uint32_t vertex_count = cmd->vertexCount;
   const uint32_t instance_count = cmd->instanceCount;
   const uint32_t first_vertex = cmd->firstVertex;
   const uint32_t first_instance = cmd->firstInstance;

   struct panlib_draw_info draw = {
      .idvs_job = idvs_job,
      .vertex_job = vertex_job,
      .tiler_job = tiler_job,

      .vertex.base = first_vertex,
      .vertex.raw_offset = first_vertex,
      .vertex.count = vertex_count,
      .instance.base = first_instance,
      .instance.count = instance_count,

      .varying_bufs.descs = varying_bufs_descs,

      .attrib_bufs.descs = attrib_bufs_descs,
      .attrib_bufs.infos = attrib_bufs_infos,
      .attrib_bufs.valid = attrib_bufs_valid,

      .attribs.descs = attribs_descs,
      .attribs.infos = attribs_infos,
      .attribs.valid = attribs_valid,

      .vertex_range = vertex_count,
      .padded_vertex_count =
         padded_vertex_count(vertex_count, instance_count, idvs_job != NULL),
      .primitive_vertex_count = primitive_vertex_count,

      .heap = heap,
   };

   panlib_patch_draw(&draw);

   *first_vertex_sysval = draw.vertex.base;
   *first_instance_sysval = draw.instance.base;
   *raw_vertex_offset_sysval = draw.vertex.raw_offset;
}

KERNEL(1)
panlib_draw_indexed_indirect_helper(
   global VkDrawIndexedIndirectCommand *cmd, global uint8_t *index_buffer_ptr,
   global struct libpan_draw_helper_index_min_max_result *index_min_max_res,
   uint32_t index_size, uint32_t primitive_vertex_count,
   uint32_t attrib_bufs_valid, uint32_t attribs_valid,
   global struct poly_heap *heap,
   global struct mali_attribute_buffer_packed *varying_bufs_descs,
   global struct mali_attribute_buffer_packed *attrib_bufs_descs,
   global struct libpan_draw_helper_attrib_buf_info *attrib_bufs_infos,
   global struct mali_attribute_packed *attribs_descs,
   global struct libpan_draw_helper_attrib_info *attribs_infos,
   global uint32_t *first_vertex_sysval, global uint32_t *first_instance_sysval,
   global uint32_t *raw_vertex_offset_sysval, global uint8_t *idvs_job,
   global uint8_t *vertex_job, global uint8_t *tiler_job)
{
   const uint32_t index_count = cmd->indexCount;
   const uint32_t first_index = cmd->firstIndex;
   const uint32_t first_instance = cmd->firstInstance;
   const uint32_t instance_count = cmd->instanceCount;
   const int32_t vertex_offset = cmd->vertexOffset;
   const uint32_t min_vertex = index_min_max_res->min;
   const uint32_t max_vertex = index_min_max_res->max;
   const uint32_t vertex_range = max_vertex - min_vertex + 1;

   struct panlib_draw_info draw = {
      .idvs_job = idvs_job,
      .vertex_job = vertex_job,
      .tiler_job = tiler_job,

      .index.size = index_size,
      .index.offset = first_index,
      .vertex.base = vertex_offset,
      .vertex.raw_offset = min_vertex + vertex_offset,
      .vertex.count = index_count,
      .instance.base = first_instance,
      .instance.count = instance_count,

      .varying_bufs.descs = varying_bufs_descs,

      .attrib_bufs.descs = attrib_bufs_descs,
      .attrib_bufs.infos = attrib_bufs_infos,
      .attrib_bufs.valid = attrib_bufs_valid,

      .attribs.descs = attribs_descs,
      .attribs.infos = attribs_infos,
      .attribs.valid = attribs_valid,

      .vertex_range = vertex_range,
      .padded_vertex_count =
         padded_vertex_count(vertex_range, instance_count, idvs_job != NULL),
      .primitive_vertex_count = primitive_vertex_count,
      .indices = index_buffer_ptr,

      .heap = heap,
   };

   panlib_patch_draw(&draw);

   *first_vertex_sysval = draw.vertex.base;
   *first_instance_sysval = draw.instance.base;
   *raw_vertex_offset_sysval = draw.vertex.raw_offset;
}

KERNEL(64)
panlib_draw_index_minmax_search_helper(global uint8_t *index_buffer_ptr,
                                       global VkDrawIndexedIndirectCommand *cmd,
                                       global atomic_uint *min_ptr,
                                       global atomic_uint *max_ptr,
                                       uint32_t index_bytes_log2__3,
                                       uint8_t primitive_restart__2)
{
   /* Max count of values to process per thread */
   const uint32_t max_count_per_thread = 1024;

   const uint32_t index_bit_size = (1 << index_bytes_log2__3) * 8;
   const uint32_t start = cmd->firstIndex;
   const uint32_t index_count = cmd->indexCount;

   uint32_t base_idx = cl_global_id.x * max_count_per_thread;

   /* If the thread is out of range, bail out */
   if (base_idx >= index_count)
      return;

   /* Compute expected max iteration to do in this thread */
   uint32_t count = MIN2(max_count_per_thread, index_count - base_idx);

   /* Sanity check so nothing weird will happen */
   assert(base_idx + count <= index_count);

   uint32_t local_min = ((uint64_t)1 << index_bit_size) - 1;
   uint32_t local_max = 0;

   switch (index_bit_size) {
#define MINMAX_SEARCH_CASE(sz)                                                 \
   case sz: {                                                                  \
      global uint##sz##_t *indices = (global uint##sz##_t *)index_buffer_ptr;  \
      for (uint32_t i = 0; i < count; i++) {                                   \
         uint32_t val = (uint32_t)indices[start + base_idx + i];               \
         if (primitive_restart__2 && val == UINT##sz##_MAX)                    \
            continue;                                                          \
         local_min = min(local_min, val);                                      \
         local_max = max(local_max, val);                                      \
      }                                                                        \
      break;                                                                   \
   }
      MINMAX_SEARCH_CASE(32)
      MINMAX_SEARCH_CASE(16)
      MINMAX_SEARCH_CASE(8)
#undef MINMAX_SEARCH_CASE
   default:
      assert(0 && "Invalid index size");
   }

   atomic_fetch_min(min_ptr, local_min);
   atomic_fetch_max(max_ptr, local_max);
}
#elif PAN_ARCH == 9

/* Valhall JM has no indirect draw support in hardware either, but unlike
 * Bifrost, a draw is a single MALLOC_VERTEX job whose varying memory is
 * allocated by the tiler from the heap, so there's no need to know the vertex
 * range ahead of time. The CPU emits the whole job, and the helper below
 * patches the few fields that depend on the indirect parameters, along with
 * what the vertex shader reads of them.
 *
 * The patching primitives live in jm_patch.h.
 */

/* GPU-side draw parameters for an array of draws: one invocation per draw,
 * dispatched with panlib_1d(number of draws in the array). Invocation i
 * completes everything the CPU could not know about draw i:
 *
 *  - Jobs. The MALLOC_VERTEX jobs of the draws are laid out as an array,
 *    jobs_per_draw consecutive jobs for each draw (one per layer or view the
 *    draw is replayed on), job_stride bytes apart. All the jobs of a draw get
 *    the same counts, base vertex and index address. A draw that has nothing
 *    to draw, that is past the draw count or that fails the predicate has
 *    its jobs turned into Null jobs. jobs_per_draw may be zero, to only
 *    patch what the shaders read.
 *
 *  - Commands. Draw i reads its command at cmds + i * cmd_stride, a
 *    VkDrawIndirectCommand, or a VkDrawIndexedIndirectCommand for the indexed
 *    variant of the kernel (indexed__2). A zero stride gives the same command
 *    to all the draws. struct poly_indirect_draw has the layout of both, so
 *    the draw a geometry or tessellation kernel wrote in struct
 *    poly_geometry_params can be passed as is, see below.
 *
 *  - Draw count. Draw i has index first_draw + i in its draw call: that is
 *    its gl_DrawID, and it is only drawn if this is less than max_draw_count
 *    and than the count at draw_count_addr if there is a count buffer (a null
 *    address means none). first_draw lets a draw call be split over several
 *    arrays: pass the index of the first draw of the array and
 *    max_draw_count for the whole call.
 *
 *  - Indices. v9 has no index buffer size in the job, so the helper is what
 *    keeps indexed draws inside the index buffer: indexCount is clamped to
 *    index_range_el - firstIndex, both in indices, and the index address is
 *    index_buffer + (firstIndex << index_size_log2). index_range_el is the
 *    size of the bound range, not what is left after firstIndex. With
 *    robust_heap, the poly heap of the device, the indices past the range
 *    read as zeros instead, see jm_robust_index.h: a draw that goes past it
 *    allocates space in the heap and records the copy in robust_copies[draw]
 *    for panlib_jm_copy_indirect_indices to execute (clamped as above if the
 *    heap has no room left).
 *
 *  - FAUs. Each draw owns faus_per_draw consecutive FAU blocks (one if all
 *    the jobs of a draw share their push uniforms, jobs_per_draw if each job
 *    has its own), fau_stride bytes apart, at faus. The helper writes
 *    gl_BaseVertex, gl_BaseInstance and gl_DrawID at first_vertex_offset,
 *    base_instance_offset and draw_id_offset in each block,
 *    PANLIB_JM_NO_SYSVAL meaning the shader doesn't read the value.
 *
 *  - Attribute descriptors. Per-instance attributes (instance_attribs_mask)
 *    get the base instance folded in their offset, see
 *    panlib_jm_patch_instance_attribs(). Each draw has its own copy of the
 *    descriptors, attribs_stride bytes apart, at attribs.
 *
 * Draws that are not drawn only get their job type written, their FAUs and
 * attribute descriptors are left alone.
 *
 * Everything is written, nothing is accumulated, so the helper can run again
 * on the same memory when the batch is submitted again.
 *
 * Generated draws: when the draw comes out of the geometry/tessellation
 * kernels of src/poly, pass the address of poly_geometry_params::draw as
 * cmds with a zero cmd_stride and max_draw_count = 1. If the draw is indexed
 * (poly_gs_indexed()), index_buffer is the base of the poly heap,
 * index_range_el its size in indices and index_size_log2 is 2: first_index
 * is an offset in the heap. The base instance reads as zero, and so does the
 * vertex offset of an indexed draw. The job that writes the command must be
 * done before this one starts: make the helper depend on it (struct
 * panvk_jm_draw::indirect_dep in PanVK).
 *
 * The CPU side of the contract is in src/panfrost/vulkan/jm/panvk_cmd_jobs.h,
 * rule 4: the helper is queued with Suppress Prefetch, the jobs right after
 * it, depending on it through slot 1, all but the last with Suppress Prefetch
 * as well.
 */
KERNEL(1)
panlib_draw_indirect_array_helper(
   global uint8_t *jobs, uint32_t job_stride, uint32_t jobs_per_draw,
   uint64_t cmds, uint32_t cmd_stride, uint32_t max_draw_count,
   uint64_t draw_count_addr, uint32_t first_draw, uint32_t index_size_log2,
   uint64_t index_buffer, uint32_t index_range_el, uint32_t indexed__2,
   global struct poly_heap *robust_heap,
   global struct panlib_jm_robust_index_copy *robust_copies,
   global uint8_t *faus,
   uint32_t fau_stride, uint32_t faus_per_draw, uint32_t first_vertex_offset,
   uint32_t base_instance_offset, uint32_t draw_id_offset,
   uint32_t attribs_stride, uint64_t attribs,
   constant struct panlib_jm_instance_attrib *instance_attribs,
   uint32_t instance_attribs_mask, uint64_t pred_addr, uint32_t pred_inverted)
{
   const uint32_t draw = cl_global_id.x;
   const uint32_t draw_id = first_draw + draw;
   global uint8_t *job = jobs + ((uint64_t)draw * jobs_per_draw * job_stride);

   bool enabled =
      draw_id < panlib_jm_draw_count(draw_count_addr, max_draw_count) &&
      panlib_jm_predicate_pass(pred_addr, pred_inverted);

   uint32_t index_count = 0, instance_count = 0, first_instance = 0;
   int32_t vertex_offset = 0;
   uint64_t indices = 0;
   struct panlib_jm_robust_index_copy copy_rec = { 0 };

   if (enabled) {
      /* VkDrawIndirectCommand and VkDrawIndexedIndirectCommand only have
       * 32-bit members and agree on the first two. */
      constant uint32_t *cmd =
         (constant uint32_t *)(cmds + ((uint64_t)draw * cmd_stride));

      index_count = cmd[0];
      instance_count = cmd[1];

      if (indexed__2) {
         const uint32_t first_index = cmd[2];

         vertex_offset = cmd[3];
         first_instance = cmd[4];

         const uint32_t in_range =
            poly_index_buffer_range_el(index_range_el, first_index);
         uint64_t robust_indices = 0;

         indices = index_buffer + ((uint64_t)first_index << index_size_log2);

         if (instance_count != 0 && index_count > in_range && robust_heap) {
            const uint32_t count =
               in_range + min(index_count - in_range,
                              (uint32_t)PANLIB_JM_ROBUST_ZERO_INDICES);
            const uint64_t size_B = (uint64_t)count << index_size_log2;
            global uchar *copy = panlib_jm_heap_try_alloc(robust_heap, size_B);

            if (copy) {
               robust_indices = (uintptr_t)copy;
               copy_rec.dst = robust_indices;
               copy_rec.src = indices;
               copy_rec.in_range = in_range;
               copy_rec.count = count;
               indices = robust_indices;
               index_count = count;
            }
         }

         if (!robust_indices)
            index_count = min(index_count, in_range);
      } else {
         vertex_offset = cmd[2];
         first_instance = cmd[3];
      }

      enabled = index_count != 0 && instance_count != 0;
   }

   if (robust_copies)
      robust_copies[draw] = copy_rec;

   for (uint32_t i = 0; i < jobs_per_draw; i++, job += job_stride) {
      if (enabled) {
         panlib_patch_malloc_vertex_job(job, index_count, instance_count,
                                        vertex_offset, indices);
      } else {
         panlib_jm_job_set_enabled(job, MALI_JOB_TYPE_MALLOC_VERTEX, false);
      }
   }

   if (!enabled)
      return;

   global uint8_t *fau = faus + ((uint64_t)draw * faus_per_draw * fau_stride);

   for (uint32_t i = 0; i < faus_per_draw; i++, fau += fau_stride) {
      panlib_jm_write_sysval(fau, first_vertex_offset, vertex_offset);
      panlib_jm_write_sysval(fau, base_instance_offset, first_instance);
      panlib_jm_write_sysval(fau, draw_id_offset, draw_id);
   }

   if (instance_attribs_mask) {
      panlib_jm_patch_instance_attribs(
         (global uint32_t *)(attribs + ((uint64_t)draw * attribs_stride)),
         instance_attribs, instance_attribs_mask, first_instance);
   }
}

/* Commands that say by themselves whether their draw happens. A draw of an
 * indirect draw call is left out if its index is not below the count of the
 * count buffer, or if the predicate fails. The helper above sees to that for
 * the jobs it completes, but it runs last: whatever sizes work from the
 * command of a draw before that (the compute jobs in front of a draw that
 * emulates a geometry shader) would have to repeat the test in each of its
 * kernels.
 *
 * This kernel does it once instead. One invocation per draw, dispatched with
 * panlib_1d(number of draws): invocation i copies the command of draw i to
 * out_cmds if the draw happens, and writes an empty command there if it
 * doesn't. An empty command (all zeros) draws nothing whoever reads it, so
 * the copies are consumed without a count buffer.
 *
 * cmds, cmd_stride, max_draw_count, draw_count_addr, first_draw and the
 * predicate are what panlib_draw_indirect_array_helper takes. The copies are
 * packed: a VkDrawIndirectCommand every 16 bytes, or a
 * VkDrawIndexedIndirectCommand every 20 bytes for the indexed variant of the
 * kernel (indexed__2).
 *
 * Whoever reads a copy waits for this job. Only kernels read them, so the
 * dependency is enough (rule 4e of src/panfrost/vulkan/jm/panvk_cmd_jobs.h).
 * Everything is written, nothing accumulated: the kernel can run again when
 * the batch is submitted again.
 */
KERNEL(1)
panlib_resolve_indirect_draws(global uint32_t *out_cmds, uint64_t cmds,
                              uint32_t cmd_stride, uint32_t max_draw_count,
                              uint64_t draw_count_addr, uint32_t first_draw,
                              uint32_t indexed__2, uint64_t pred_addr,
                              uint32_t pred_inverted)
{
   const uint32_t draw = cl_global_id.x;
   const uint32_t cmd_words = indexed__2 ? 5 : 4;
   global uint32_t *out = out_cmds + (draw * cmd_words);

   const bool drawn =
      (first_draw + draw) <
         panlib_jm_draw_count(draw_count_addr, max_draw_count) &&
      panlib_jm_predicate_pass(pred_addr, pred_inverted);

   if (drawn) {
      constant uint32_t *cmd =
         (constant uint32_t *)(cmds + ((uint64_t)draw * cmd_stride));

      for (uint32_t i = 0; i < cmd_words; i++)
         out[i] = cmd[i];
   } else {
      for (uint32_t i = 0; i < cmd_words; i++)
         out[i] = 0;
   }
}

#endif
