/*
 * Copyright (C) 2025 Arm Ltd.
 * Copyright (c) 2022 Amazon.com, Inc. or its affiliates.
 * Copyright (C) 2019-2022 Collabora, Ltd.
 * Copyright (C) 2019 Red Hat Inc.
 * Copyright (C) 2018 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#include "pan_shader.h"
#include "nir/tgsi_to_nir.h"
#include "util/u_memory.h"
#include "util/u_prim.h"
#include "nir_builder.h"
#include "nir_serialize.h"
#include "pan_bo.h"
#include "pan_context.h"
#include "pan_compiler.h"
#include "pan_nir.h"
#include "pan_poly.h"
#include "pan_trace.h"
#include "compiler/bifrost/bifrost_compile.h"
#include "panfrost/compiler/midgard/midgard_quirks.h"
#include "shader_enums.h"

static struct panfrost_uncompiled_shader *
panfrost_alloc_shader(const nir_shader *nir)
{
   struct panfrost_uncompiled_shader *so =
      rzalloc(NULL, struct panfrost_uncompiled_shader);

   simple_mtx_init(&so->lock, mtx_plain);
   util_dynarray_init(&so->variants, so);

   so->nir = nir;

   /* Serialize the NIR to a binary blob that we can hash for the disk
    * cache. Drop unnecessary information (like variable names) so the
    * serialized NIR is smaller, and also to let us detect more isomorphic
    * shaders when hashing, increasing cache hits.
    */
   struct blob blob;
   blob_init(&blob);
   nir_serialize(&blob, nir, true);
   _mesa_blake3_compute(blob.data, blob.size, so->nir_blake3);
   blob_finish(&blob);

   return so;
}

static struct panfrost_compiled_shader *
panfrost_alloc_variant(struct panfrost_uncompiled_shader *so)
{
   return util_dynarray_grow(&so->variants, struct panfrost_compiled_shader, 1);
}

static bool
lower_load_poly_line_smooth_enabled(nir_builder *b, nir_intrinsic_instr *intrin,
                                    void *data)
{
   if (intrin->intrinsic != nir_intrinsic_load_poly_line_smooth_enabled)
      return false;

   b->cursor = nir_before_instr(&intrin->instr);
   nir_def_replace(&intrin->def, nir_imm_true(b));
   return true;
}

/* From the OpenGL 4.6 spec 14.3.1:
 *
 *    If MULTISAMPLE is disabled, multisample rasterization of all primitives
 *    is equivalent to single-sample (fragment-center) rasterization, except
 *    that the fragment coverage value is set to full coverage.
 *
 * So always use the original sample mask when multisample is disabled */
static bool
lower_sample_mask_writes(nir_builder *b, nir_intrinsic_instr *intrin,
                         void *data)
{
   if (intrin->intrinsic != nir_intrinsic_store_output)
      return false;

   if (nir_intrinsic_io_semantics(intrin).location != FRAG_RESULT_SAMPLE_MASK)
      return false;

   b->cursor = nir_before_instr(&intrin->instr);

   nir_def *orig = nir_load_sample_mask(b);
   nir_def *new =
      nir_bcsel_pan(b, nir_load_multisampled_pan(b), intrin->src[0].ssa, orig);
   nir_src_rewrite(&intrin->src[0], new);

   return true;
}

/* The compute variants of graphics stages run as 1x1x1 workgroups, one per
 * vertex or primitive, and rely on workgroup merging. */
static void
make_compute_variant(nir_shader *nir)
{
   nir->info.stage = MESA_SHADER_COMPUTE;
   memset(&nir->info.cs, 0, sizeof(nir->info.cs));
   nir->info.workgroup_size[0] = 1;
   nir->info.workgroup_size[1] = 1;
   nir->info.workgroup_size[2] = 1;
   nir->xfb_info = NULL;

   /* Shaders made from a graphics stage keep its uniform layout, and the
    * ones poly_nir_lower_gs() builds from nothing have no uniforms. */
   nir->info.first_ubo_is_default_ubo = true;
}

static bool
lower_compute_vs_attrib_handle(nir_builder *b, nir_intrinsic_instr *intr,
                               void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   /* Vertex attributes come from the attribute table, as for the hardware
    * vertex stage. panfrost_nir_lower_res_indices() only does this for
    * vertex and fragment shaders, and this one is compiled as a compute
    * shader. */
   nir_intrinsic_set_base(
      intr, pan_res_handle(PAN_TABLE_ATTRIBUTE, nir_intrinsic_base(intr)));
   return true;
}

static bool
lower_compute_vs_ids(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   unsigned comp;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_vertex_id_zero_base:
      comp = 0;
      break;
   case nir_intrinsic_load_instance_id:
      comp = 1;
      break;
   default:
      return false;
   }

   b->cursor = nir_before_instr(&intr->instr);
   nir_def *id = nir_channel(b, nir_load_global_invocation_id(b, 32), comp);
   nir_def_replace(&intr->def, id);
   return true;
}

/* The emulated stages pass varyings through memory as 32-bit values, the
 * vertex shader may have mediump outputs (nir_lower_mediump_io). */
static bool
widen_16bit_outputs(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_store_output ||
       nir_src_bit_size(intr->src[0]) != 16)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_alu_type type = nir_intrinsic_src_type(intr);
   nir_alu_type base = nir_alu_type_get_base_type(type);
   nir_def *value = intr->src[0].ssa;

   if (base == nir_type_float)
      value = nir_f2f32(b, value);
   else if (base == nir_type_int)
      value = nir_i2i32(b, value);
   else
      value = nir_u2u32(b, value);

   nir_src_rewrite(&intr->src[0], value);
   nir_intrinsic_set_src_type(intr, base | 32);

   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   sem.medium_precision = false;
   nir_intrinsic_set_io_semantics(intr, sem);
   return true;
}

/* Turn a vertex shader into the compute shader that runs it in front of a
 * geometry shader: one invocation per vertex and instance, which fetches its
 * attributes itself (with the vertex index it reads from the index buffer)
 * and writes its outputs to poly_vertex_params::output_buffer. Same steps as
 * the compute variant of vertex shaders in PanVK. */
static void
panfrost_lower_compute_vs(nir_shader *nir)
{
   NIR_PASS(_, nir, nir_shader_intrinsics_pass, lower_compute_vs_attrib_handle,
            nir_metadata_all, NULL);
   NIR_PASS(_, nir, pan_nir_lower_vs_inputs);

   /* Attribute loads all start with the same vertex ID computation */
   NIR_PASS(_, nir, nir_opt_cse);

   NIR_PASS(_, nir, poly_nir_lower_sw_vs);
   NIR_PASS(_, nir, nir_shader_intrinsics_pass, widen_16bit_outputs,
            nir_metadata_control_flow, NULL);
   NIR_PASS(_, nir, poly_nir_lower_vs_before_gs);
   NIR_PASS(_, nir, poly_nir_lower_sysvals);

   make_compute_variant(nir);

   NIR_PASS(_, nir, nir_shader_intrinsics_pass, lower_compute_vs_ids,
            nir_metadata_control_flow, NULL);
}

/* System values of the poly lowering that are constants on Mali */
static bool
lower_poly_constants(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   nir_def *val;

   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_ro_sink_address_poly:
      val = nir_imm_int64(b, PAN_SHADER_OOB_ADDRESS);
      break;

   case nir_intrinsic_load_stat_query_address_poly:
      /* No pipeline statistics queries: the counters go to the sink */
      val = nir_imm_int64(b, PAN_SHADER_OOB_ADDRESS);
      break;

   case nir_intrinsic_load_rasterization_stream:
      /* Only vertex stream 0 is exposed */
      val = nir_imm_int(b, 0);
      break;

   case nir_intrinsic_ro_to_rw_poly:
      /* Read-only and writable mappings are the same addresses */
      val = intr->src[0].ssa;
      break;

   default:
      return false;
   }

   nir_def_replace(&intr->def, val);
   return true;
}

/* gl_Layer of a fragment shader is the value the geometry shader wrote, out
 * of range or not, which the rasterization variant copies to a generic
 * varying (panfrost_gs_shader::layer_varying), and 0 when the hardware
 * vertex stage doesn't write it. A varying of the fragment shader at the
 * location of that copy has no writer, its value is undefined. */
static bool
lower_fs_layer_input(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const unsigned layer_varying = *(const uint8_t *)data;

   if (intr->intrinsic != nir_intrinsic_load_input &&
       intr->intrinsic != nir_intrinsic_load_interpolated_input)
      return false;

   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

   if (sem.location == VARYING_SLOT_LAYER && layer_varying) {
      sem.location = layer_varying;
      nir_intrinsic_set_io_semantics(intr, sem);
      return true;
   }

   if (sem.location != VARYING_SLOT_LAYER &&
       !(layer_varying && sem.location == layer_varying))
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_zero(b, intr->def.num_components,
                                            intr->def.bit_size));
   return true;
}

/* The rasterization variant of a geometry shader that writes gl_Layer runs
 * once per layer of a layered framebuffer, with the layer it runs for in the
 * layer_id sysval (pan_jm_poly.c). As PanVK does for its draws replayed on
 * each layer (lower_replay_filter_outputs()), the vertices of the other
 * layers go to infinity, which takes their primitives out of the way. The
 * vertices of a primitive are expected to agree on the layer.
 *
 * gl_Layer is still written: the fragment shader reads its copy in a generic
 * varying (lower_fs_layer_input()). The position is stored to a local
 * variable instead, and output once at the end of the shader. The sysval is
 * read as the view index (see panfrost_nir_lower_sysvals()).
 */
struct layer_filter_state {
   nir_variable *pos;
   nir_variable *layer;

   /* How the shader outputs the position */
   nir_io_semantics pos_sem;
   nir_alu_type pos_type;
   unsigned pos_base;
   unsigned pos_mask;
};

static bool
store_layer_filter_output(nir_builder *b, nir_intrinsic_instr *intr,
                          void *data)
{
   struct layer_filter_state *state = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

   if (sem.location != VARYING_SLOT_POS && sem.location != VARYING_SLOT_LAYER)
      return false;

   /* Neither output is an array, both are 32-bit */
   nir_def *value = intr->src[0].ssa;
   assert(nir_src_is_const(intr->src[1]) && nir_src_as_uint(intr->src[1]) == 0);
   assert(value->bit_size == 32);

   const unsigned component = nir_intrinsic_component(intr);
   const unsigned mask = nir_intrinsic_write_mask(intr) << component;

   b->cursor = nir_before_instr(&intr->instr);

   if (sem.location == VARYING_SLOT_LAYER) {
      if (mask & BITFIELD_BIT(0)) {
         nir_store_var(b, state->layer, nir_channel(b, value, 0 - component),
                       0x1);
      }

      return true;
   }

   nir_def *comps[4];
   for (unsigned c = 0; c < 4; c++) {
      comps[c] = (mask & BITFIELD_BIT(c)) ? nir_channel(b, value, c - component)
                                          : nir_undef(b, 1, 32);
   }

   nir_store_var(b, state->pos, nir_vec(b, comps, 4), mask);

   state->pos_sem = sem;
   state->pos_type = nir_intrinsic_src_type(intr);
   state->pos_base = nir_intrinsic_base(intr);
   state->pos_mask |= mask;

   nir_instr_remove(&intr->instr);
   return true;
}

static bool
lower_layer_filter(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);

   if (!(nir->info.outputs_written & VARYING_BIT_LAYER))
      return nir_no_progress(impl);

   nir_builder b = nir_builder_at(nir_before_impl(impl));
   struct layer_filter_state state = {
      .pos = nir_local_variable_create(impl, glsl_vec4_type(), "pos"),
      .layer = nir_local_variable_create(impl, glsl_int_type(), "layer"),
   };

   /* An invocation that doesn't write gl_Layer goes to layer 0 */
   nir_store_var(&b, state.layer, nir_imm_int(&b, 0), 0x1);

   nir_shader_intrinsics_pass(nir, store_layer_filter_output,
                              nir_metadata_control_flow, &state);

   /* Without a position, nothing gets rasterized */
   if (state.pos_mask) {
      nir_foreach_pred(block, impl->end_block) {
         b.cursor = nir_after_block_before_jump(block);

         nir_def *reject =
            nir_ine(&b, nir_load_var(&b, state.layer), nir_load_view_index(&b));
         nir_def *inf_pos =
            nir_imm_vec4(&b, INFINITY, INFINITY, INFINITY, 1.0f);
         nir_def *pos =
            nir_bcsel(&b, reject, inf_pos, nir_load_var(&b, state.pos));

         nir_store_output(&b, pos, nir_imm_int(&b, 0), .base = state.pos_base,
                          .write_mask = state.pos_mask,
                          .src_type = state.pos_type,
                          .io_semantics = state.pos_sem);
      }
   }

   return nir_progress(true, impl, nir_metadata_control_flow);
}

static void
panfrost_shader_compile(struct panfrost_screen *screen, const nir_shader *ir,
                        struct util_debug_callback *dbg,
                        const struct pan_varying_layout *varying_layout,
                        struct panfrost_shader_key *key, unsigned req_local_mem,
                        struct panfrost_shader_binary *out)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_SHADER);

   struct panfrost_device *dev = pan_device(&screen->base);

   nir_shader *s = nir_shader_clone(NULL, ir);

   /* While graphics shaders are preprocessed at CSO create time, compute
    * kernels are not preprocessed until they're cloned since the driver does
    * not get ownership of the NIR from compute CSOs. Do this preprocessing now.
    * Compute CSOs call this function during create time, so preprocessing
    * happens at CSO create time regardless.
    */
   if (mesa_shader_stage_is_compute(s->info.stage)) {
      pan_preprocess_nir(s, dev->arch);
   }

   if (s->info.stage == MESA_SHADER_VERTEX && key->vs.compute)
      panfrost_lower_compute_vs(s);

   if (s->info.stage == MESA_SHADER_VERTEX && key->vs.layer_filter) {
      bool progress = false;

      NIR_PASS(progress, s, lower_layer_filter);
      if (progress)
         NIR_PASS(_, s, nir_lower_vars_to_ssa);
   }

   NIR_PASS(_, s, nir_shader_intrinsics_pass, lower_poly_constants,
            nir_metadata_control_flow, NULL);

   struct pan_compile_inputs inputs = {
      .arch = dev->arch,
      .model = dev->model,
   };

   /* Lower this early so the backends don't have to worry about it */
   if (s->info.stage == MESA_SHADER_VERTEX) {
      /* No IDVS for internal XFB shaders */
      inputs.no_idvs = s->info.has_transform_feedback_varyings;

      if (s->info.has_transform_feedback_varyings) {
         static const nir_lower_xfb_to_stores_options xfb_options = {
            .address_format = nir_address_format_64bit_global,
         };

         NIR_PASS(_, s, nir_opt_constant_folding);
         NIR_PASS(_, s, nir_io_add_intrinsic_xfb_info);
         NIR_PASS(_, s, nir_lower_xfb_to_stores, &xfb_options);
      }
   }

   inputs.varying_layout = varying_layout;

   if (s->info.stage == MESA_SHADER_FRAGMENT) {
      inputs.fragcolor_nr_cbufs = key->fs.nr_cbufs_for_fragcolor;

      if (s->info.inputs_read & VARYING_BIT_LAYER) {
         NIR_PASS(_, s, nir_shader_intrinsics_pass, lower_fs_layer_input,
                  nir_metadata_control_flow, &key->fs.layer_varying);
         nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
      }

      if (key->fs.sprite_coord_enable) {
         NIR_PASS(_, s, nir_lower_texcoord_replace_late,
                  key->fs.sprite_coord_enable,
                  true /* point coord is sysval */);
         /* Lower load_point_coord if present */
         NIR_PASS(_, s, pan_nir_lower_var_special_pan);
      }

      if (key->fs.clip_plane_enable) {
         NIR_PASS(_, s, nir_lower_clip_fs, key->fs.clip_plane_enable,
                  false, true);
      }

      if (key->fs.line_smooth) {
         NIR_PASS(_, s, nir_lower_poly_line_smooth, true, 16);
         NIR_PASS(_, s, nir_shader_intrinsics_pass,
                  lower_load_poly_line_smooth_enabled,
                  nir_metadata_control_flow, key);
         NIR_PASS(_, s, nir_lower_alu);
      }
   }

   if (dev->arch <= 5 && s->info.stage == MESA_SHADER_FRAGMENT) {
      if (key->fs.nr_cbufs_for_fragcolor) {
         NIR_PASS(_, s, panfrost_nir_remove_fragcolor_stores,
                  key->fs.nr_cbufs_for_fragcolor);
      }

      NIR_PASS(_, s, pan_nir_lower_framebuffer, key->fs.rt_formats,
               pan_raw_format_mask_midgard(key->fs.rt_formats), 0,
               midgard_get_quirks(dev->model->gpu_prod_id) & MIDGARD_BROKEN_BLEND_LOADS);
   }

   /* Lower resource indices */
   NIR_PASS(_, s, panfrost_nir_lower_res_indices, dev->arch);

   pan_postprocess_nir(s, &inputs, &out->info);

   if (s->info.stage == MESA_SHADER_VERTEX) {
      NIR_PASS(_, s, nir_inline_sysval,
               nir_intrinsic_load_noperspective_varyings_pan,
               key->vs.noperspective_varyings);
   }

   if (dev->arch >= 9 && mesa_shader_stage_is_compute(s->info.stage)) {
      out->info.cs.allow_merging_workgroups = valhall_can_merge_workgroups(s);
   }

   NIR_PASS(_, s, panfrost_nir_lower_sysvals, dev->arch, &out->sysvals);

   /* For now, we only allow pushing the default UBO 0, and the sysval UBO (if
    * present). Both of these are mapped on the CPU, but other UBOs are not.
    * When we switch to pushing UBOs with a compute kernel (or CSF instructions)
    * we can relax this. */
   assert(s->info.first_ubo_is_default_ubo);
   inputs.fau.pushable_ubos = BITFIELD_BIT(0);

   if (out->sysvals.sysval_count != 0) {
      inputs.fau.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   }

   inputs.fau.promote_immediates = true;

   if (dev->arch >= 9) {
      /* Always enable this for GL, it avoids crashes when using unbound
       * resources. */
      inputs.robust_descriptors = true;
   }

   out->binary = UTIL_DYNARRAY_INIT;
   screen->vtbl.compile_shader(s, &inputs, &out->binary, &out->info);

   /* Report stats only if we really got the shader compiled */
   if (out->binary.size > 0) {
      if (s->info.stage == MESA_SHADER_VERTEX &&
          out->info.vs.secondary_offset) {
         pan_stats_util_debug(dbg, "MESA_SHADER_POSITION",
                              &out->info.stats);
         pan_stats_util_debug(dbg, "MESA_SHADER_VERTEX",
                              &out->info.stats_idvs_varying);
      } else {
         pan_stats_util_debug(dbg, mesa_shader_stage_name(s->info.stage),
                              &out->info.stats);
      }
   }

   assert(req_local_mem >= out->info.wls_size);
   out->info.wls_size = req_local_mem;

   /* In both clone and tgsi_to_nir paths, the shader is ralloc'd against
    * a NULL context
    */
   ralloc_free(s);
}

static void
panfrost_shader_get(struct pipe_screen *pscreen,
                    struct panfrost_pool *shader_pool,
                    struct panfrost_pool *desc_pool,
                    struct panfrost_uncompiled_shader *uncompiled,
                    struct util_debug_callback *dbg,
                    struct panfrost_compiled_shader *state,
                    unsigned req_local_mem)
{
   struct panfrost_screen *screen = pan_screen(pscreen);
   struct panfrost_device *dev = pan_device(pscreen);

   struct panfrost_shader_binary res = {0};

   /* Try to retrieve the variant from the disk cache. If that fails,
    * compile a new variant and store in the disk cache for later reuse.
    */
   if (!panfrost_disk_cache_retrieve(screen->disk_cache, uncompiled,
                                     &state->key, &res)) {

      /* Only use the varying_layout for FS if the key agrees */
      bool use_layout = uncompiled->nir->info.stage != MESA_SHADER_FRAGMENT ||
                        state->key.fs.vs_varying_layout.known != 0;
      const struct pan_varying_layout *varying_layout =
         use_layout ? &uncompiled->vs_varying_layout : NULL;
      panfrost_shader_compile(screen, uncompiled->nir, dbg, varying_layout,
                              &state->key, req_local_mem, &res);

      panfrost_disk_cache_store(screen->disk_cache, uncompiled, &state->key,
                                &res);
   }

   state->info = res.info;
   state->sysvals = res.sysvals;

   if (res.binary.size) {
      state->bin = panfrost_pool_take_ref(
         shader_pool,
         pan_pool_upload_aligned(&shader_pool->base, res.binary.data,
                                 res.binary.size, 128));
   }

   util_dynarray_fini(&res.binary);

   /* Don't upload RSD for fragment shaders since they need draw-time
    * merging for e.g. depth/stencil/alpha. RSDs are replaced by simpler
    * shader program descriptors on Valhall, which can be preuploaded even
    * for fragment shaders. */
   bool upload =
      !(uncompiled->nir->info.stage == MESA_SHADER_FRAGMENT && dev->arch <= 7);
   screen->vtbl.prepare_shader(state, desc_pool, upload);

   panfrost_analyze_sysvals(state);
}

static void
panfrost_build_vs_key(struct panfrost_context *ctx,
                      struct panfrost_vs_key *key,
                      struct panfrost_uncompiled_shader *uncompiled)
{
   struct panfrost_uncompiled_shader *fs = ctx->uncompiled[MESA_SHADER_FRAGMENT];

   /* In front of a geometry or tessellation shader, the vertex shader writes
    * its outputs to memory and has nothing to do with the fragment shader.
    * The hardware vertex stage is then the rasterization variant of the
    * geometry shader or the hardware variant of the evaluation shader, a
    * vertex shader of its own. */
   if (uncompiled == ctx->uncompiled[MESA_SHADER_VERTEX] &&
       (ctx->uncompiled[MESA_SHADER_GEOMETRY] ||
        ctx->uncompiled[MESA_SHADER_TESS_CTRL] ||
        ctx->uncompiled[MESA_SHADER_TESS_EVAL] ||
        uncompiled->nir->info.next_stage == MESA_SHADER_GEOMETRY ||
        uncompiled->nir->info.next_stage == MESA_SHADER_TESS_CTRL)) {
      key->compute = true;
      return;
   }

   assert(fs != NULL && "too early");
   key->noperspective_varyings = fs->noperspective_varyings;

   const struct panfrost_uncompiled_shader *gs =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];

   if (gs && uncompiled == gs->gs->rast)
      key->layer_filter = panfrost_gs_layer_filter(ctx);
}

static void
panfrost_build_fs_key(struct panfrost_context *ctx,
                      struct panfrost_fs_key *key,
                      struct panfrost_uncompiled_shader *uncompiled)
{
   const nir_shader *nir = uncompiled->nir;

   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct pipe_framebuffer_state *fb = &ctx->pipe_framebuffer;
   struct pipe_rasterizer_state *rast = (void *)ctx->rasterizer;

   /* gl_FragColor lowering needs the number of colour buffers */
   if (uncompiled->fragcolor_lowered) {
      key->nr_cbufs_for_fragcolor = fb->nr_cbufs;
   }

   /* Point sprite lowering needed on Bifrost and newer */
   if (dev->arch >= 6 && rast && ctx->active_prim == MESA_PRIM_POINTS) {
      key->sprite_coord_enable = rast->sprite_coord_enable;
   }

   /* User clip plane lowering needed everywhere */
   if (rast) {
      key->clip_plane_enable = rast->clip_plane_enable;

      if (u_reduced_prim(ctx->active_prim) == MESA_PRIM_LINES)
         key->line_smooth = rast->line_smooth;
   }

   if (!key->clip_plane_enable)
      key->vs_varying_layout = uncompiled->vs_varying_layout;

   /* Vertex shaders don't write gl_Layer (no vs_layer_viewport), the
    * rasterization variant of a geometry shader may. */
   if (nir->info.inputs_read & VARYING_BIT_LAYER) {
      const struct panfrost_uncompiled_shader *gs =
         ctx->uncompiled[MESA_SHADER_GEOMETRY];

      key->layer_varying = gs ? gs->gs->layer_varying : 0;
   }

   if (dev->arch <= 5) {
      u_foreach_bit(i, (nir->info.outputs_read >> FRAG_RESULT_DATA0)) {
         enum pipe_format fmt = PIPE_FORMAT_R8G8B8A8_UNORM;

         if ((fb->nr_cbufs > i) && fb->cbufs[i].texture)
            fmt = fb->cbufs[i].format;

         if (pan_blendable_formats_v6[fmt].internal)
            fmt = PIPE_FORMAT_NONE;

         key->rt_formats[i] = fmt;
      }
   }
}

static void
panfrost_build_key(struct panfrost_context *ctx,
                   struct panfrost_shader_key *key,
                   struct panfrost_uncompiled_shader *uncompiled)
{
   const nir_shader *nir = uncompiled->nir;

   switch (nir->info.stage) {
   case MESA_SHADER_VERTEX:
      panfrost_build_vs_key(ctx, &key->vs, uncompiled);
      break;
   case MESA_SHADER_FRAGMENT:
      panfrost_build_fs_key(ctx, &key->fs, uncompiled);
      break;
   default:
      break;
   }
}

static struct panfrost_compiled_shader *
panfrost_new_variant_locked(struct panfrost_context *ctx,
                            struct panfrost_uncompiled_shader *uncompiled,
                            struct panfrost_shader_key *key)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_compiled_shader *prog = panfrost_alloc_variant(uncompiled);

   *prog = (struct panfrost_compiled_shader){
      .key = *key,
      .stream_output = uncompiled->stream_output,
   };

   panfrost_shader_get(ctx->base.screen, &ctx->shaders, &ctx->descs, uncompiled,
                       &ctx->base.debug, prog, 0);

   prog->earlyzs = pan_earlyzs_analyze(&prog->info, dev->arch);

   return prog;
}

static void
panfrost_bind_shader_state(struct pipe_context *pctx, void *hwcso,
                           mesa_shader_stage type)
{
   struct panfrost_context *ctx = pan_context(pctx);
   ctx->uncompiled[type] = hwcso;
   ctx->prog[type] = NULL;

   ctx->dirty |= PAN_DIRTY_TLS_SIZE;
   ctx->dirty_shader[type] |= PAN_DIRTY_STAGE_SHADER;

   if (hwcso)
      panfrost_update_shader_variant(ctx, type);
}

void
panfrost_update_shader_variant(struct panfrost_context *ctx,
                               mesa_shader_stage type)
{
   /* No shader variants for compute */
   if (type == MESA_SHADER_COMPUTE)
      return;

   /* A tessellation control shader is represented by its compute variant,
    * which has no key. */
   if (type == MESA_SHADER_TESS_CTRL) {
      struct panfrost_uncompiled_shader *tcs = ctx->uncompiled[type];

      ctx->prog[type] =
         tcs ? util_dynarray_begin(&tcs->tess->variant->variants) : NULL;
      return;
   }

   /* We need linking information, defer this */
   if ((type == MESA_SHADER_FRAGMENT && !ctx->uncompiled[MESA_SHADER_VERTEX]) ||
       ((type == MESA_SHADER_VERTEX || type == MESA_SHADER_GEOMETRY ||
         type == MESA_SHADER_TESS_EVAL) &&
        !ctx->uncompiled[MESA_SHADER_FRAGMENT]))
      return;

   /* Also defer, happens with GALLIUM_HUD */
   if (!ctx->uncompiled[type])
      return;

   /* Match the appropriate variant. A geometry shader is represented by its
    * rasterization variant, a tessellation evaluation shader by its hardware
    * variant: the hardware vertex stage of their draws. */
   struct panfrost_uncompiled_shader *uncompiled = ctx->uncompiled[type];
   if (type == MESA_SHADER_GEOMETRY)
      uncompiled = uncompiled->gs->rast;
   else if (type == MESA_SHADER_TESS_EVAL)
      uncompiled = uncompiled->tess->variant;

   if (!uncompiled) {
      ctx->prog[type] = NULL;
      return;
   }

   struct panfrost_compiled_shader *compiled = NULL;

   simple_mtx_lock(&uncompiled->lock);

   struct panfrost_shader_key key = {0};
   panfrost_build_key(ctx, &key, uncompiled);

   util_dynarray_foreach(&uncompiled->variants, struct panfrost_compiled_shader,
                         so) {
      if (memcmp(&key, &so->key, sizeof(key)) == 0) {
         compiled = so;
         break;
      }
   }

   if (compiled == NULL)
      compiled = panfrost_new_variant_locked(ctx, uncompiled, &key);

   ctx->prog[type] = compiled;

   simple_mtx_unlock(&uncompiled->lock);
}

static void
panfrost_bind_vs_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_shader_state(pctx, hwcso, MESA_SHADER_VERTEX);

   /* Fragment shaders are linked with vertex shaders */
   struct panfrost_context *ctx = pan_context(pctx);
   panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);
}

static void
panfrost_bind_fs_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_shader_state(pctx, hwcso, MESA_SHADER_FRAGMENT);

   /* Vertex shaders are linked with fragment shaders */
   struct panfrost_context *ctx = pan_context(pctx);
   panfrost_update_shader_variant(ctx, MESA_SHADER_VERTEX);
   panfrost_update_shader_variant(ctx, MESA_SHADER_TESS_EVAL);
   panfrost_update_shader_variant(ctx, MESA_SHADER_GEOMETRY);
}

static void
panfrost_bind_gs_state(struct pipe_context *pctx, void *hwcso)
{
   struct panfrost_context *ctx = pan_context(pctx);

   panfrost_bind_shader_state(pctx, hwcso, MESA_SHADER_GEOMETRY);

   /* The vertex shader runs as a compute job in front of a geometry shader,
    * and the hardware vertex stage the fragment shader is linked with is the
    * rasterization variant of the geometry shader. */
   panfrost_update_shader_variant(ctx, MESA_SHADER_VERTEX);
   panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);
   ctx->dirty_shader[MESA_SHADER_VERTEX] |= PAN_DIRTY_STAGE_SHADER;
   ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
}

/* In front of tessellation shaders, the vertex shader runs as its compute
 * variant, and the hardware vertex stage the fragment shader is linked with
 * is the hardware variant of the evaluation shader. */
static void
panfrost_bind_tess_state(struct pipe_context *pctx, void *hwcso,
                         mesa_shader_stage stage)
{
   struct panfrost_context *ctx = pan_context(pctx);

   panfrost_bind_shader_state(pctx, hwcso, stage);

   panfrost_update_shader_variant(ctx, MESA_SHADER_VERTEX);
   panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);
   ctx->dirty_shader[MESA_SHADER_VERTEX] |= PAN_DIRTY_STAGE_SHADER;
   ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
}

static void
panfrost_bind_tcs_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_tess_state(pctx, hwcso, MESA_SHADER_TESS_CTRL);
}

static void
panfrost_bind_tes_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_tess_state(pctx, hwcso, MESA_SHADER_TESS_EVAL);
}

static unsigned
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

static struct panfrost_shader_key
panfrost_default_shader_key(struct panfrost_uncompiled_shader *so)
{
   struct panfrost_shader_key key = {0};

   /* A vertex shader linked with a geometry or tessellation control shader
    * runs as its compute variant. The linker may have narrowed its
    * gl_Position write to the components the next stage reads, which
    * hardware vertex shader lowering doesn't expect. */
   if (so->nir->info.stage == MESA_SHADER_VERTEX &&
       (so->nir->info.next_stage == MESA_SHADER_GEOMETRY ||
        so->nir->info.next_stage == MESA_SHADER_TESS_CTRL))
      key.vs.compute = true;

   if (so->nir->info.stage == MESA_SHADER_FRAGMENT) {
      /* gl_FragColor lowering needs the number of colour buffers on desktop
      * GL, where it acts as an implicit broadcast to all colour buffers.
      *
      * However, gl_FragColor is a legacy feature, so assume that if
      * gl_FragColor is used, there is only a single render target. The
      * implicit broadcast is neither especially useful nor required by GLES.
      */
      if (so->fragcolor_lowered)
         key.fs.nr_cbufs_for_fragcolor = 1;

      key.fs.vs_varying_layout = so->vs_varying_layout;

      if (so->nir->info.inputs_read & VARYING_BIT_LAYER)
         key.fs.layer_varying = so->vs_layer_varying;
   }

   return key;
}

/* The outputs of a geometry shader that only transform feedback reads:
 * every store to them is marked as no varying. Outputs that feed the
 * rasterizer, such as gl_Layer, are never among them even when the fragment
 * shader doesn't read them. */
struct gs_output_use {
   uint64_t varying;
   uint64_t xfb_only;
};

static bool
collect_gs_output_use(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct gs_output_use *use = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   const uint64_t slots =
      BITFIELD64_RANGE(sem.location, MAX2(sem.num_slots, 1));

   if (sem.no_varying &&
       !nir_slot_is_sysval_output(sem.location, MESA_SHADER_FRAGMENT))
      use->xfb_only |= slots;
   else
      use->varying |= slots;

   return false;
}

/* Remove the outputs of the rasterization variant of a geometry shader that
 * only transform feedback reads, which the transform feedback variant
 * captures. */
static bool
remove_gs_xfb_only_output(nir_builder *b, nir_intrinsic_instr *intr,
                          void *data)
{
   const uint64_t *xfb_only = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   if (!(*xfb_only & BITFIELD64_BIT(sem.location)))
      return false;

   nir_instr_remove(&intr->instr);
   return true;
}

static bool
copy_layer_output(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const uint8_t *layer_varying = data;

   if (intr->intrinsic != nir_intrinsic_store_output ||
       nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_LAYER)
      return false;

   b->cursor = nir_after_instr(&intr->instr);
   nir_store_output(b, intr->src[0].ssa, intr->src[1].ssa,
                    .write_mask = nir_intrinsic_write_mask(intr),
                    .component = nir_intrinsic_component(intr),
                    .src_type = nir_intrinsic_src_type(intr),
                    .io_semantics.location = *layer_varying,
                    .io_semantics.num_slots = 1);
   return true;
}

/* A shader made by the emulation of a stage, see pan_poly.h. It is compiled
 * right away with the default key; a vertex shader gets more variants when
 * it is linked. */
static struct panfrost_uncompiled_shader *
panfrost_create_emulation_shader(struct panfrost_context *ctx, nir_shader *nir)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   NIR_PASS(_, nir, poly_nir_lower_sysvals);
   NIR_PASS(_, nir, nir_lower_global_vars_to_local);

   struct panfrost_uncompiled_shader *so = panfrost_alloc_shader(nir);
   ralloc_steal(so, nir);

   if (nir->info.stage == MESA_SHADER_VERTEX) {
      struct pan_varying_layout *varying_layout = &so->vs_varying_layout;
      pan_varying_collect_formats(varying_layout, nir, dev->arch, false);
      pan_build_varying_layout_compact(varying_layout, nir, dev->arch);
   }

   struct panfrost_shader_key key = panfrost_default_shader_key(so);
   panfrost_new_variant_locked(ctx, so, &key);

   return so;
}

/* Split a geometry shader into the shaders that emulate it */
static void
panfrost_create_gs_variants(struct panfrost_context *ctx,
                            struct panfrost_uncompiled_shader *so)
{
   struct panfrost_gs_shader *gs = rzalloc(so, struct panfrost_gs_shader);
   nir_shader *main = nir_shader_clone(NULL, so->nir);
   nir_shader *count = NULL, *rast = NULL, *xfb = NULL, *pre = NULL;

   struct gs_output_use use = {0};
   nir_shader_intrinsics_pass(main, collect_gs_output_use, nir_metadata_all,
                              &use);
   uint64_t xfb_only = use.xfb_only & ~use.varying;

   /* Transform feedback is captured by a variant of its own, which the
    * driver runs while capturing, and the rasterization variant captures
    * nothing. */
   NIR_PASS(_, main, poly_nir_lower_gs_xfb_cs, &count, &rast, &xfb, &pre,
            &gs->info);

   nir_shader *cs[PANFROST_GS_NUM_COMPUTE_VARIANTS] = {
      [PANFROST_GS_VARIANT_MAIN] = main,
      [PANFROST_GS_VARIANT_COUNT] = count,
      [PANFROST_GS_VARIANT_PRE] = pre,
      [PANFROST_GS_VARIANT_XFB] = xfb,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cs); i++) {
      if (!cs[i])
         continue;

      make_compute_variant(cs[i]);
      gs->cs[i] = panfrost_create_emulation_shader(ctx, cs[i]);
   }

   assert(rast->info.stage == MESA_SHADER_VERTEX);

   if (xfb_only) {
      NIR_PASS(_, rast, nir_shader_intrinsics_pass, remove_gs_xfb_only_output,
               nir_metadata_control_flow, &xfb_only);
      NIR_PASS(_, rast, nir_opt_dce);
   }

   /* gl_Layer also goes to the first generic varying the rasterization
    * variant doesn't write, for fragment shaders (lower_fs_layer_input()).
    * The output limits leave one free when gl_Layer is written. */
   nir_shader_gather_info(rast, nir_shader_get_entrypoint(rast));
   const uint32_t generic_outputs =
      rast->info.outputs_written >> VARYING_SLOT_VAR0;

   if ((rast->info.outputs_written & VARYING_BIT_LAYER) &&
       ~generic_outputs != 0) {
      gs->layer_varying = VARYING_SLOT_VAR0 + ffs(~generic_outputs) - 1;
      NIR_PASS(_, rast, nir_shader_intrinsics_pass, copy_layer_output,
               nir_metadata_control_flow, &gs->layer_varying);
      nir_shader_gather_info(rast, nir_shader_get_entrypoint(rast));
   }

   /* The outputs of the rasterization variant are written with a zero base,
    * the varying layout needs real ones. */
   NIR_PASS(_, rast, nir_recompute_io_bases, nir_var_shader_out);
   gs->rast = panfrost_create_emulation_shader(ctx, rast);

   so->gs = gs;
}

bool
panfrost_gs_layer_filter(struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *gs =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];

   return gs &&
          (gs->gs->rast->nir->info.outputs_written & VARYING_BIT_LAYER) &&
          panfrost_fb_layer_count(pan_device(ctx->base.screen),
                                  &ctx->pipe_framebuffer) > 1;
}

struct panfrost_compiled_shader *
panfrost_gs_compute_variant(const struct panfrost_gs_shader *gs,
                            enum panfrost_gs_variant variant)
{
   struct panfrost_uncompiled_shader *so = gs->cs[variant];

   return so ? util_dynarray_begin(&so->variants) : NULL;
}

static bool
collect_xfb_gs_output(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct poly_passthrough_gs_key *key = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   const bool direct = nir_src_is_const(intr->src[1]);
   const unsigned first =
      sem.location + (direct ? nir_src_as_uint(intr->src[1]) : 0);
   const unsigned num_slots = direct ? 1 : MAX2(sem.num_slots, 1);
   const unsigned comps =
      direct ? nir_intrinsic_component(intr) +
                  util_last_bit(nir_intrinsic_write_mask(intr))
             : 4;

   /* The compute variant of the vertex shader writes 32-bit values
    * (widen_16bit_outputs()). */
   const nir_alu_type type =
      nir_alu_type_get_base_type(nir_intrinsic_src_type(intr)) | 32;

   for (unsigned slot = first; slot < first + num_slots; slot++) {
      if (slot >= NUM_TOTAL_VARYING_SLOTS)
         break;

      key->output_components[slot] =
         MIN2(MAX2(key->output_components[slot], comps), 4);
      if (key->output_types[slot] == nir_type_invalid)
         key->output_types[slot] = type;
   }

   return false;
}

/* Prepare a vertex shader that captures transform feedback to do it like a
 * geometry shader does (pan_poly.h): the key of the geometry shader that
 * passes its outputs through, and its compute variant. nir is the shader
 * with its I/O lowered and its transform feedback stores still there. */
static void
panfrost_create_xfb_capture(struct panfrost_context *ctx,
                            struct panfrost_uncompiled_shader *so,
                            const nir_shader *nir)
{
   const uint16_t output_count = nir->xfb_info->output_count;
   const size_t key_size = poly_passthrough_gs_key_size(output_count);
   struct poly_passthrough_gs_key *key = rzalloc_size(so, key_size);

   key->outputs = nir->info.outputs_written;
   key->clip_distance_array_size = nir->info.clip_distance_array_size;
   key->cull_distance_array_size = nir->info.cull_distance_array_size;
   memcpy(key->xfb_stride, nir->info.xfb_stride, sizeof(key->xfb_stride));
   memcpy(&key->xfb_info, nir->xfb_info, nir_xfb_info_size(output_count));

   nir_shader_intrinsics_pass((nir_shader *)nir, collect_xfb_gs_output,
                              nir_metadata_all, key);

   /* Outputs that are declared and never stored are passed along as
    * undefined values. */
   u_foreach_bit64(loc, key->outputs) {
      if (key->output_components[loc] == 0) {
         key->output_components[loc] =
            nir_slot_num_components(loc, MESA_SHADER_VERTEX) ?: 4;
      }

      if (key->output_types[loc] == nir_type_invalid) {
         key->output_types[loc] =
            (loc == VARYING_SLOT_POS || loc == VARYING_SLOT_PSIZ)
               ? nir_type_float32
               : nir_type_uint32;
      }
   }

   so->xfb_gs_key = key;
   so->xfb_gs_key_size = key_size;

   /* The compute variant writes every output, the ones only transform
    * feedback reads included, to memory. */
   nir_shader *vs = nir_shader_clone(NULL, nir);
   vs->info.next_stage = MESA_SHADER_GEOMETRY;
   vs->info.has_transform_feedback_varyings = false;
   ralloc_free(vs->xfb_info);
   vs->xfb_info = NULL;
   memset(vs->info.xfb_stride, 0, sizeof(vs->info.xfb_stride));

   so->xfb_vs = panfrost_alloc_shader(vs);
   ralloc_steal(so->xfb_vs, vs);

   struct panfrost_shader_key vs_key = panfrost_default_shader_key(so->xfb_vs);
   assert(vs_key.vs.compute);
   panfrost_new_variant_locked(ctx, so->xfb_vs, &vs_key);
}

/* Make the geometry shader that captures the transform feedback of vs for
 * draws of the decomposed primitive type prim. It only needs the variants
 * that capture: nothing is rasterized from it. */
static struct panfrost_gs_shader *
panfrost_create_xfb_gs(struct panfrost_context *ctx,
                       struct panfrost_uncompiled_shader *vs,
                       enum mesa_prim prim)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct poly_passthrough_gs_key *key =
      ralloc_memdup(NULL, vs->xfb_gs_key, vs->xfb_gs_key_size);
   key->prim = prim;

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY,
      pan_get_nir_shader_compiler_options(dev->arch, MESA_SHADER_GEOMETRY,
                                          false),
      "transform feedback of a vertex shader");
   poly_nir_passthrough_gs(&b, key);
   ralloc_free(key);

   nir_shader *main = b.shader;
   main->info.io_lowered = true;

   struct panfrost_gs_shader *gs = rzalloc(vs, struct panfrost_gs_shader);
   nir_shader *count = NULL, *rast = NULL, *xfb = NULL, *pre = NULL;

   NIR_PASS(_, main, poly_nir_lower_gs_xfb_cs, &count, &rast, &xfb, &pre,
            &gs->info);
   ralloc_free(rast);

   /* The main variant only writes the index buffer of a dynamic topology,
    * which transform feedback then reads. */
   if (gs->info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED) {
      ralloc_free(main);
      main = NULL;
   }

   nir_shader *cs[PANFROST_GS_NUM_COMPUTE_VARIANTS] = {
      [PANFROST_GS_VARIANT_MAIN] = main,
      [PANFROST_GS_VARIANT_COUNT] = count,
      [PANFROST_GS_VARIANT_PRE] = pre,
      [PANFROST_GS_VARIANT_XFB] = xfb,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cs); i++) {
      if (!cs[i])
         continue;

      make_compute_variant(cs[i]);
      gs->cs[i] = panfrost_create_emulation_shader(ctx, cs[i]);
   }

   return gs;
}

const struct panfrost_gs_shader *
panfrost_xfb_gs(struct panfrost_context *ctx,
                struct panfrost_uncompiled_shader *vs, enum mesa_prim prim)
{
   /* The geometry shader emulation takes no quads or polygons */
   if (!vs->xfb_gs_key || prim >= MESA_PRIM_QUADS)
      return NULL;

   assert(prim == u_decomposed_prim(prim));

   simple_mtx_lock(&vs->lock);

   if (!vs->xfb_gs[prim])
      vs->xfb_gs[prim] = panfrost_create_xfb_gs(ctx, vs, prim);

   const struct panfrost_gs_shader *gs = vs->xfb_gs[prim];

   simple_mtx_unlock(&vs->lock);

   return gs->cs[PANFROST_GS_VARIANT_XFB] ? gs : NULL;
}

struct panfrost_compiled_shader *
panfrost_xfb_vs_variant(struct panfrost_uncompiled_shader *vs)
{
   return vs->xfb_vs ? util_dynarray_begin(&vs->xfb_vs->variants) : NULL;
}

/* A tessellation control shader runs as a compute job with one workgroup per
 * patch and one invocation per output vertex, so barrier() has to hold back
 * the whole workgroup. poly_nir_lower_tcs() narrows the barriers that only
 * guard shader outputs to a subgroup, which is smaller than the biggest
 * output patch here. */
static bool
widen_tcs_barrier(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_barrier ||
       nir_intrinsic_execution_scope(intr) != SCOPE_SUBGROUP)
      return false;

   nir_intrinsic_set_execution_scope(intr, SCOPE_WORKGROUP);
   if (nir_intrinsic_memory_scope(intr) == SCOPE_SUBGROUP)
      nir_intrinsic_set_memory_scope(intr, SCOPE_WORKGROUP);

   return true;
}

/* Make the variant that emulates a tessellation shader, see pan_poly.h */
static void
panfrost_create_tess_variant(struct panfrost_context *ctx,
                             struct panfrost_uncompiled_shader *so)
{
   struct panfrost_tess_shader *tess = rzalloc(so, struct panfrost_tess_shader);
   nir_shader *nir = nir_shader_clone(NULL, so->nir);

   /* The tessellation info aliases the compute info, which the variants
    * overwrite: gather it first. */
   tess->mode = nir->info.tess._primitive_mode;
   tess->spacing = nir->info.tess.spacing;
   tess->ccw = nir->info.tess.ccw;
   tess->point_mode = nir->info.tess.point_mode;

   if (nir->info.stage == MESA_SHADER_TESS_CTRL) {
      tess->output_patch_size = nir->info.tess.tcs_vertices_out;
      tess->nr_patch_outputs =
         util_last_bit(nir->info.patch_outputs_written);
      tess->output_stride = poly_tcs_output_stride(nir);
      tess->per_vertex_outputs = poly_tcs_per_vertex_outputs(nir);

      /* Inputs come from the buffer the compute variant of the vertex shader
       * writes, outputs go to a buffer the draw allocates, and the patch and
       * the invocation are taken from the workgroup and the thread. */
      NIR_PASS(_, nir, poly_nir_lower_tcs, false);

      /* The per-vertex variables of a tessellation control shader are not
       * valid declarations in a compute shader, and nothing refers to them
       * any more. */
      NIR_PASS(_, nir, nir_remove_dead_variables,
               nir_var_shader_in | nir_var_shader_out, NULL);
      NIR_PASS(_, nir, nir_shader_intrinsics_pass, widen_tcs_barrier,
               nir_metadata_control_flow, NULL);

      make_compute_variant(nir);
      nir->info.workgroup_size[0] = tess->output_patch_size;
   } else {
      assert(nir->info.stage == MESA_SHADER_TESS_EVAL);

      /* Linked with a geometry shader, the outputs are those that shader
       * reads, gl_Position included, and the draws are not supported (see
       * panfrost_single_draw_tess()): there is no hardware variant. */
      if (nir->info.next_stage == MESA_SHADER_GEOMETRY) {
         ralloc_free(nir);
         so->tess = tess;
         return;
      }

      /* The variant is a vertex shader, where the per-vertex inputs of an
       * evaluation shader are not valid declarations, and nothing refers to
       * them any more. */
      NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_shader_in, NULL);

      /* The evaluation shader becomes the vertex shader of an indexed draw
       * the tessellator generates: the index names the patch and the vertex
       * in the patch, which is where the tessellation coordinate and the
       * outputs of the control shader are fetched from. */
      NIR_PASS(_, nir, poly_nir_lower_tes, true);
      assert(nir->info.stage == MESA_SHADER_VERTEX);

      /* It feeds the rasterizer, whatever the program links it with. */
      nir->info.next_stage = MESA_SHADER_FRAGMENT;

      NIR_PASS(_, nir, nir_recompute_io_bases, nir_var_shader_out);
      NIR_PASS(_, nir, nir_opt_constant_folding);
   }

   tess->variant = panfrost_create_emulation_shader(ctx, nir);
   so->tess = tess;
}

static void *
panfrost_create_shader_state(struct pipe_context *pctx,
                             const struct pipe_shader_state *cso)
{
   PAN_TRACE_FUNC(PAN_TRACE_GL_SHADER);

   nir_shader *nir = (cso->type == PIPE_SHADER_IR_TGSI)
                        ? tgsi_to_nir(cso->tokens, pctx->screen, false)
                        : cso->ir.nir;

   struct panfrost_uncompiled_shader *so = panfrost_alloc_shader(nir);

   /* The driver gets ownership of the nir_shader for graphics. The NIR is
    * ralloc'd. Free the NIR when we free the uncompiled shader.
    */
   ralloc_steal(so, nir);

   so->stream_output = cso->stream_output;
   so->nir = nir;

   /* PLS lowering is not taken care of by glsl_to_nir(), so do it here. */
   if (nir->info.stage == MESA_SHADER_FRAGMENT &&
       nir->info.fs.accesses_pixel_local_storage) {
      /* Delete any unaccessed PLS vars.  If we never read or write it, we
       * don't need it anymore.  The data will sit in tile memory untouched.
       * This prevents us from inserting unnecessary loads and stores for
       * untouched inout PLS vars.  For untouched out PLS vars, the garbage
       * that's sitting there now is just as good as the garbage we'd write.
       *
       * This prevents nir_lower_io_vars_to_temporaries() from adding
       * redundant copies to/from unused inout vars.
       */
      NIR_PASS(_, nir, nir_remove_dead_variables,
               nir_var_mem_pixel_local, NULL);

      /* Lower PLS vars to temporaries before we lower IOs. */
      NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries,
               nir_shader_get_entrypoint(nir), nir_var_mem_pixel_local);

      /* We need to lower all the copy_deref's introduced by lower_io_to-
       * _temporaries before calling nir_lower_io.
       */
      NIR_PASS(_, nir, nir_split_var_copies);
      NIR_PASS(_, nir, nir_lower_var_copies);
      NIR_PASS(_, nir, nir_lower_global_vars_to_local);

      /* Lower all PLS IOs. */
      NIR_PASS(_, nir, nir_lower_io, nir_var_mem_pixel_local, glsl_type_size,
               0);

      /* Lower and remove dead derefs and variables to clean up the IR. */
      NIR_PASS(_, nir, nir_lower_vars_to_ssa);
      NIR_PASS(_, nir, nir_opt_dce);
      NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_function_temp, NULL);

      /* Re-run gather_info() to get the latest accesses_pixel_local_storage
       * state.
       */
      nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   }

   struct panfrost_device *dev = pan_device(pctx->screen);

   if (nir->info.stage == MESA_SHADER_FRAGMENT &&
       nir->info.outputs_written & BITFIELD_BIT(FRAG_RESULT_COLOR)) {
      /* Bifrost and newer handle gl_FragColor in the backend, but Midgard
       * still needs the frontend lowering.  Must happen before IO lowering
       */
      if (dev->arch <= 5) {
         assert(!nir->info.io_lowered);
         NIR_PASS(_, nir, nir_lower_fragcolor,
                  nir->info.fs.color_is_dual_source ? 1 : 8);
      }
      so->fragcolor_lowered = true;
   }

   /* Then run the suite of lowering and optimization, including I/O lowering */
   pan_preprocess_nir(nir, dev->arch);

   /* Usually IO is lowered by gallium, but TTN doesn't */
   if (!nir->info.io_lowered) {
      NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees,
               nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
      NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
               glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);
      /* nir_lower_io just computes offsets based on the original deref and
       * lower_indirect_derefs ensures that the array derefs have a constant
       * index.  Constant-fold to get us actual constants in in load/store
       * instructions.
       */
      NIR_PASS(_, nir, nir_opt_constant_folding);
   }

   if (nir->info.stage == MESA_SHADER_FRAGMENT) {
      so->noperspective_varyings =
         pan_nir_collect_noperspective_varyings_fs(nir);

      NIR_PASS(_, nir, nir_shader_intrinsics_pass,
               lower_sample_mask_writes, nir_metadata_control_flow, NULL);

      if (nir->info.fs.accesses_pixel_local_storage)
         NIR_PASS(_, nir, panfrost_nir_lower_pls, pan_screen(pctx->screen));
   }

   if (nir->info.stage == MESA_SHADER_VERTEX &&
       nir->info.next_stage != MESA_SHADER_GEOMETRY &&
       nir->info.next_stage != MESA_SHADER_TESS_CTRL) {
      struct pan_varying_layout *varying_layout = &so->vs_varying_layout;
      pan_varying_collect_formats(varying_layout, nir, dev->arch, false);
      pan_build_varying_layout_compact(varying_layout, nir, dev->arch);
   }

   struct panfrost_context *ctx = pan_context(pctx);

   /* A geometry shader is never compiled as such, only the shaders that
    * emulate it are. Transform feedback is part of them. */
   if (nir->info.stage == MESA_SHADER_GEOMETRY) {
      panfrost_create_gs_variants(ctx, so);
      return so;
   }

   /* Same for tessellation shaders. Transform feedback captures nothing from
    * them. */
   if (nir->info.stage == MESA_SHADER_TESS_CTRL ||
       nir->info.stage == MESA_SHADER_TESS_EVAL) {
      panfrost_create_tess_variant(ctx, so);
      return so;
   }

   /* If this shader uses transform feedback, compile the transform
    * feedback program. This is a special shader variant.
    */

   if (so->nir->xfb_info) {
      /* With geometry shaders exposed, the GPU keeps the offsets in the
       * transform feedback buffers, and the vertex shader captures the way
       * a geometry shader does. The transform feedback program still
       * captures the primitive types the emulation of geometry shaders
       * doesn't take. */
      if (nir->info.stage == MESA_SHADER_VERTEX &&
          panfrost_has_geometry_shaders(dev))
         panfrost_create_xfb_capture(ctx, so, nir);

      so->xfb = calloc(1, sizeof(struct panfrost_compiled_shader));
      so->xfb->key.vs.is_xfb = true;

      panfrost_shader_get(ctx->base.screen, &ctx->shaders, &ctx->descs, so,
                          &ctx->base.debug, so->xfb, 0);

      /* Since transform feedback is handled via the transform
       * feedback program, the original program no longer uses XFB
       */
      pan_nir_remove_xfb(nir);
   }

   /* If we're not using separate shaders, the FS can use VS varying_layout to
    * optimize loads (LD_VAR_BUF instead of LD_VAR).  Gallium won't provide us
    * with the VS directly, so we need to delay the default variant compilation
    * until link time
    */
   if (nir->info.stage == MESA_SHADER_FRAGMENT && !nir->info.separate_shader)
      return so;

   /* Compile the program. We don't use vertex shader keys, so there will
    * be no further vertex shader variants. We do have fragment shader
    * keys, but we can still compile with a default key that will work most
    * of the time.
    */
   struct panfrost_shader_key key = panfrost_default_shader_key(so);

   /* Creating a CSO is single-threaded, so it's ok to use the
    * locked function without explicitly taking the lock. Creating a
    * default variant acts as a precompile.
    */
   panfrost_new_variant_locked(ctx, so, &key);

   return so;
}

static void panfrost_delete_shader_state(struct pipe_context *pctx,
                                         void *so);

/* Delete the shaders that emulate a geometry shader. The structure itself
 * belongs to the CSO it was made for. */
static void
panfrost_delete_gs_variants(struct pipe_context *pctx,
                            struct panfrost_gs_shader *gs)
{
   if (gs->rast)
      panfrost_delete_shader_state(pctx, gs->rast);

   for (unsigned i = 0; i < ARRAY_SIZE(gs->cs); i++) {
      if (gs->cs[i])
         panfrost_delete_shader_state(pctx, gs->cs[i]);
   }
}

static void
panfrost_delete_shader_state(struct pipe_context *pctx, void *so)
{
   struct panfrost_uncompiled_shader *cso =
      (struct panfrost_uncompiled_shader *)so;

   if (cso->tess && cso->tess->variant)
      panfrost_delete_shader_state(pctx, cso->tess->variant);

   if (cso->gs)
      panfrost_delete_gs_variants(pctx, cso->gs);

   if (cso->xfb_vs)
      panfrost_delete_shader_state(pctx, cso->xfb_vs);

   for (unsigned p = 0; p < ARRAY_SIZE(cso->xfb_gs); p++) {
      if (cso->xfb_gs[p])
         panfrost_delete_gs_variants(pctx, cso->xfb_gs[p]);
   }

   util_dynarray_foreach(&cso->variants, struct panfrost_compiled_shader, so) {
      panfrost_bo_unreference(so->bin.bo);
      panfrost_bo_unreference(so->state.bo);
      panfrost_bo_unreference(so->linkage.bo);
   }

   if (cso->xfb) {
      panfrost_bo_unreference(cso->xfb->bin.bo);
      panfrost_bo_unreference(cso->xfb->state.bo);
      panfrost_bo_unreference(cso->xfb->linkage.bo);
      free(cso->xfb);
   }

   simple_mtx_destroy(&cso->lock);

   ralloc_free(so);
}

static void
panfrost_link_shader(struct pipe_context *pctx, void** handles)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_uncompiled_shader *vs = handles[MESA_SHADER_VERTEX];
   struct panfrost_uncompiled_shader *tes = handles[MESA_SHADER_TESS_EVAL];
   struct panfrost_uncompiled_shader *gs = handles[MESA_SHADER_GEOMETRY];
   struct panfrost_uncompiled_shader *fs = handles[MESA_SHADER_FRAGMENT];

   if (!fs || fs->nir->info.separate_shader)
      return;

   /* The fragment shader is linked with the hardware vertex stage: the
    * vertex shader, the hardware variant of the tessellation evaluation
    * shader, or the rasterization variant of the geometry shader.
    */
   for (unsigned i = 0; i < MESA_SHADER_MESH_STAGES; i++) {
      if (i != MESA_SHADER_VERTEX && i != MESA_SHADER_TESS_CTRL &&
          i != MESA_SHADER_TESS_EVAL && i != MESA_SHADER_GEOMETRY &&
          i != MESA_SHADER_FRAGMENT)
         assert(handles[i] == NULL);
   }

   /* Only copy the varying layout if we have a VS, sometimes we don't have one
    * (e.g. fixed-function VS), in those cases we just compile a default FS.
    */
   if (gs)
      fs->vs_varying_layout = gs->gs->rast->vs_varying_layout;
   else if (tes && tes->tess->variant)
      fs->vs_varying_layout = tes->tess->variant->vs_varying_layout;
   else if (vs)
      fs->vs_varying_layout = vs->vs_varying_layout;

   fs->vs_layer_varying = gs ? gs->gs->layer_varying : 0;

   simple_mtx_lock(&fs->lock);

   struct panfrost_shader_key key = panfrost_default_shader_key(fs);
   panfrost_new_variant_locked(ctx, fs, &key);

   simple_mtx_unlock(&fs->lock);
}

/*
 * Create a compute CSO. As compute kernels do not require variants, they are
 * precompiled, creating both the uncompiled and compiled shaders now.
 */
static void *
panfrost_create_compute_state(struct pipe_context *pctx,
                              const struct pipe_compute_state *cso)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_uncompiled_shader *so = panfrost_alloc_shader(cso->prog);
   struct panfrost_compiled_shader *v = panfrost_alloc_variant(so);
   memset(v, 0, sizeof *v);

   assert(cso->ir_type == PIPE_SHADER_IR_NIR && "TGSI kernels unsupported");

   panfrost_shader_get(pctx->screen, &ctx->shaders, &ctx->descs, so,
                       &ctx->base.debug, v, cso->static_shared_mem);

   /* The NIR becomes invalid after this. For compute kernels, we never
    * need to access it again. Don't keep a dangling pointer around.
    */
   ralloc_free((void *)so->nir);
   so->nir = NULL;

   return so;
}

static void
panfrost_bind_compute_state(struct pipe_context *pipe, void *cso)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_uncompiled_shader *uncompiled = cso;

   ctx->uncompiled[MESA_SHADER_COMPUTE] = uncompiled;

   ctx->prog[MESA_SHADER_COMPUTE] =
      uncompiled ? util_dynarray_begin(&uncompiled->variants) : NULL;
}

static void
panfrost_get_compute_state_info(struct pipe_context *pipe, void *cso,
                                struct pipe_compute_state_object_info *info)
{
   struct panfrost_device *dev = pan_device(pipe->screen);
   struct panfrost_uncompiled_shader *uncompiled = cso;
   struct panfrost_compiled_shader *cs =
      util_dynarray_begin(&uncompiled->variants);

   info->max_threads = pan_compute_max_thread_count(&dev->kmod.dev->props,
                                                    cs->info.work_reg_count);
   info->private_memory = cs->info.tls_size;
   info->simd_sizes = pan_subgroup_size(dev->arch);
   info->preferred_simd_size = info->simd_sizes;
}

void
panfrost_shader_context_init(struct pipe_context *pctx)
{
   pctx->create_vs_state = panfrost_create_shader_state;
   pctx->delete_vs_state = panfrost_delete_shader_state;
   pctx->bind_vs_state = panfrost_bind_vs_state;

   pctx->create_fs_state = panfrost_create_shader_state;
   pctx->delete_fs_state = panfrost_delete_shader_state;
   pctx->bind_fs_state = panfrost_bind_fs_state;

   pctx->create_gs_state = panfrost_create_shader_state;
   pctx->delete_gs_state = panfrost_delete_shader_state;
   pctx->bind_gs_state = panfrost_bind_gs_state;

   pctx->create_tcs_state = panfrost_create_shader_state;
   pctx->delete_tcs_state = panfrost_delete_shader_state;
   pctx->bind_tcs_state = panfrost_bind_tcs_state;

   pctx->create_tes_state = panfrost_create_shader_state;
   pctx->delete_tes_state = panfrost_delete_shader_state;
   pctx->bind_tes_state = panfrost_bind_tes_state;

   pctx->link_shader = panfrost_link_shader;

   pctx->create_compute_state = panfrost_create_compute_state;
   pctx->bind_compute_state = panfrost_bind_compute_state;
   pctx->get_compute_state_info = panfrost_get_compute_state_info;
   pctx->delete_compute_state = panfrost_delete_shader_state;
}
