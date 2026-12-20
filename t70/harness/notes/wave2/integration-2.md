# integration-2 — wave 2 on one branch

Branch `feat/integration-2`, worktree `wt/integration-2`, builds `build/integration-2`
(default options) and `build/integration-2-zink` (`-Dgallium-drivers=panfrost,zink`,
real directory `wt/integration-2/build-zink`, self-ignored by a `.gitignore` inside it).
Base `feat/integration-all` `3b3025c1e925`. 35 commits (31 picked, 4 added), linear, nothing pushed.
Everything below ran on the drm-shim (it executes nothing).

## Order and what was picked

`dxvk-feature-audit` (5) → `xfb` (9) → `raster-clip` (4) → `tess` (9) → two
integration commits → `zink-bringup` (4) → two integration commits. Every commit
of the five branches is there; none was left out. The feature branches and their
worktrees are untouched (only their `build/` directories were removed, 3.0 GB each).

## Conflicts and how they were resolved

| Pick | File | Resolution |
|---|---|---|
| raster-clip 1 (drop GS input variables) | `panvk_vX_shader.c` | xfb's `poly_nir_lower_gs_xfb_cs` call kept, the `nir_remove_dead_variables` line of raster-clip put in front of it |
| raster-clip 2 (clip in the FS) | `panvk_shader.h` | both: `panvk_xfb_gs_variant()` and `panvk_fs_clip_is_inert()`; `get_passthrough_gs`/`cleanup_passthrough_gs_cache` and `create_clip_distance_fs` |
| | `panvk_vX_shader.c` | both helper groups kept; `panvk_compile_shader()` has xfb's `vs_varying_layout` and raster-clip's `fs_clip_distances`; `create_shader()` passes the layout and 0 |
| tess 4 (compile tess shaders) | `panvk_vX_shader.c` | helpers of all three kept; `panvk_compile_shader()` takes `fs_clip_distances` and `linked_fs`; `compile_shaders()` computes both; (de)serialization: geometry (with xfb's passthrough flag) / tess info / vertex passthrough key, the tess error path destroys the shader like xfb's does |
| tess 5 (kernels) | `libpan/meson.build` | both `.cl` files |
| tess 7 (export GS stages) | `jm/panvk_vX_cmd_draw_poly.c`, `jm/panvk_cmd_poly.h` | xfb renamed the statistics stage to pre-GS and added the XFB and query counter stages. `jm_poly_init_gs_params()` ends with `poly_prepare_pre_gs()`; `jm_poly_prepare_gs_jobs()` also prepares the XFB job; `jm_poly_queue_gs_stages()` queues SW VS, pre-GS, GS main, XFB, query counters. Commit message and header comments say so |
| tess 8 (tessellate) | `jm/panvk_cmd_buffer.h` | DCD key has `fs_clips` and `tess_flips_front_face` |
| | `jm/panvk_cmd_poly.h` | xfb declarations kept, tess comment of `jm_poly_draw` |
| | `jm/panvk_vX_cmd_draw_poly.c` | chain init: `gs_main`/`gs_stats` NULL-safe (tess), `xfb` (kept off for tessellated chains in this commit), `pre_gs` from primitives generated only with a GS |
| tess 9 (advertise) | `panvk_vX_physical_device.c` | both `has_transform_feedback()` and `has_tessellation_shaders()` |
| zink 4 (alphaToOne) | `docs/relnotes/new_features.txt` | both sets of lines |

## Commits added by the integration (all lexia lim)

1. `24e8821d976 panvk/jm: capture transform feedback of geometry shaders behind tessellation`
   `panlib_tess_gs_setup_jm` gets the XFB job to size (as `panlib_gs_setup_indirect_jm`),
   zeroes `gp->input_primitives` when it drops the draw (same reason as xfb's fix for the
   indirect setup kernel), `PANVK_JM_TESS_GS_JOBS_PER_DRAW` 8 → 9 + 2 * streams, chain
   `xfb` on for tessellated draws.
2. `e71c9b314d2 panvk: record the clip distances of tessellation evaluation shaders`
   Without it the TES hardware variant had `vs.clip_distance_count == 0` and nothing was
   clipped after tessellation.
3. `8ca9bb221cb panvk: drop the IO variables of tessellation shaders once their IO is lowered`
   Found by `dEQP-VK.clipping.user_defined.clip_distance.vert_tess*` with the option on:
   NIR validation assert (`validate_var_decl`, compact `gl_out[].gl_ClipDistance` in the
   compute shader of the TCS). Same class as raster-clip's GS fix. Unreachable on either
   branch alone (tess had no clip distances, raster-clip no tessellation).
4. `cc29a809e8f panvk: accept the point size a passthrough geometry shader adds`
   Found by `smoke-zink.sh` (gles-smoke through Zink, option on): assert "Passthrough GS
   output without a slot in the varying layout of the vertex shader" for a points draw
   whose VS writes no gl_PointSize under transform feedback. This is a bug of feat/xfb
   by itself (the assert was added there in its review round); CTS always writes the
   point size, so its runs never hit it. Only generic slots must match now; hardware
   slots the GS adds are appended to the copied layout.

## Checks

At the tip `cc29a809e8f`:
- `build.sh` both builds: ninja exit 0, 0 warning lines (first Zink configure: the base's
  Rust warning + `VA_DISPLAY_ANDROID is deprecated` from the VA frontend).
- `test.sh`: Ok 13, Fail 0 (12 + raster-clip's `poly_nir_passthrough_gs_test`).
- `smoke.sh`: ALL OK. `smoke-gl.sh`: ALL OK. `smoke-zink.sh`: ALL OK.
- After each feature (dxvk, xfb, raster-clip, tess): build exit 0, smoke.sh ALL OK.
- Each commit from the first conflicted pick on built in a temporary worktree: see the
  structured result.

### Vulkan baseline (19 953 cases, default options)

`run-shim.sh build/integration-2 caselists/baseline.txt`: Pass 1058, Fail 7994, Skip 10785,
Crash 115, Timeout 1. Exit 1 (its reference is the old panvk-v9 baseline):
"worse than the base build (46)", "not in the base build's baseline (3)".
Same list on `wt/integration-all/build`, run at the same time: Pass 1047, Fail 7362,
Skip 11422, Crash 121, Timeout 1, "worse (35)", "new crashes (13)".

Crash classes, integration-2: shim:query-never-available 80, shim:device-lost 19,
runner:unparsed-result 10, shim:no-dmabuf-export 6, timeout 1
(`spirv_assembly...constant_data`, also in the base). No `DRIVER:` class.

The 3 "new crashes": `multiview.dynamic_rendering.readback_implicit_clear.no_queries.15`
(shim:device-lost), `query_pool.frag_invocations.occlusion.primary` (shim:device-lost),
`query_pool.frag_invocations.occlusion.secondary_with_vertex_color` (shim:query-never-available).

The 46 "worse": 4 `api.image_clearing` Pass→Fail, 13 `fragment_operations.occlusion_query`
Pass→Fail, 3 `glsl.texture_functions` Pass→Fail, 21 `query_pool.occlusion_query.copy_reset_results_*`
Pass→Fail, 1 `renderpasses...multisample_resolve.r8_uint.max_attachments_4_samples_4` Pass→Fail,
1 multiview Fail→Crash, 2 query_pool Fail/Skip→Crash (the three above). 24 of them are
also in the list of the integration-all run.

Per-case join with the integration-all run: 599 Skip→Fail and 38 Skip→Pass (exposure:
conditional_rendering nested command buffer cases 574, clipping 44, multiview nested 12,
api.command_buffers nested 5, copy_and_blit 2), 35 Pass→Fail, 2 Pass→Crash, 2 Fail→Crash,
9 Fail→Pass, 9 Crash→Fail, 1 Crash→Pass. The 39 cases that got worse (Pass→x, x→Crash)
were run alone on both builds, twice: 14 Pass / 19 Fail / 6 Crash on each of the four
runs, every case the same. They flip with what ran before them in the same process
(newly exposed cases shift the groups), not with the build.

### GL baseline (19 552 cases)

`run-shim-gl.sh build/integration-2 caselists/gl-baseline.txt`: Pass 7533, Fail 6783,
Skip 3790, Warn 41, Crash/Timeout/Missing 0, 1405 not run (KHR-GLES32). Exit 1:
"worse than the base (21)" (all Pass→Fail: 15 KHR internalformat/aggressive_optimizations,
6 dEQP readback cases), 20 Fail→Pass, extensions and limits "5 change(s), 0 lost"
(added GL_ARM_shader_framebuffer_fetch_depth_stencil, GL_EXT_shader_non_constant_global_initializers,
GL_OES_texture_compression_astc; raised MAX_ARRAY_TEXTURE_LAYERS 2048→4096,
NUM_COMPRESSED_TEXTURE_FORMATS 51→71), new crashes 0.
The stored GL baseline is of feat/queries. The same list on `wt/integration-all/build`
gives the same counts, the same 21 and 20, the same 5 changes; per-case join of the two
runs: 0 differences. Wave 2 changes nothing in the GL driver's results.

### Feature groups, `panvk_enable_gs_xfb=true`

- tessellation.*, clipping.*, geometry.*, transform_feedback.primitive_restart.*,
  rasterization.provoking_vertex.transform_feedback.*, draw.renderpass.shader_layer.*,
  pipeline.monolithic.no_position.*, conditional_rendering.transform_feedback.* (1980):
  integration-2 Fail 992, Pass 13, Skip 975, Crash 0, Timeout 0; integration-all Fail 252,
  Pass 5, Skip 1723. Join: only Skip→Fail (740) and Skip→Pass (8).
- transform_feedback.simple.* FRACTION=6 (1317): Pass 168, Fail 92, Skip 969, Crash 88
  (all shim:device-lost).
- transform_feedback.fuzz.* FRACTION=4 (542): Fail 197, Skip 345.
- transform_feedback.primitives_generated_query.* FRACTION=100 (1079): Fail 240, Skip 541,
  Crash 298 (all shim:device-lost).
- transform_feedback.simple.*clip* (87): Fail 32, Skip 55, Crash 0.
- Traces (`run-shim.sh --trace`), "pandecode-check: clean":
  transform_feedback.simple.xfb_clipdistance_1_256 (4 compute),
  clipping.user_defined.clip_distance.vert_tess.1 (8 compute, 1 malloc vertex, 2 write value,
  1 suppress-prefetch; DCD: forward pixel kill off, shader modifies coverage),
  clip_distance.vert_tess_geom.2_fragmentshader_read (11 compute, 3 suppress-prefetch),
  transform_feedback.simple.depth_clip_control_tese (1 compute).
- gdb on xfb_clipdistance_1_256: the vertex shader has clip_distance_count 7, its
  passthrough key 7, the rasterization variant of the passthrough GS 7 (the check
  raster-clip's notes asked for).

### Zink (build/integration-2-zink, shim poses as panfrost 1.5)

| | ES | desktop GL | GL extensions (ES / GL) |
|---|---|---|---|
| defaults | OpenGL ES 2.0 (GLSL ES 1.0.16) | 2.1 (GLSL 1.20) | 100 / 281 |
| `panvk_enable_gs_xfb=true` | OpenGL ES 3.1 (GLSL ES 3.10) | 4.2 Compatibility Profile (GLSL 4.20) | 158 / 299 |

Renderer `zink Vulkan 1.4(Mali-G57 MC4 (MESA_PANVK))`.
With the option, what the next versions lack (`requirements-gsxfb-true.txt`):
- GL 4.3: ARB_compute_shader ← maxComputeWorkGroupInvocations >= 1024 (the shim reports 256).
- GL 4.5: ARB_ES3_1_compatibility (same limit), ARB_cull_distance ← shaderCullDistance.
- ES 3.2: OES_primitive_bounding_box and OES_texture_cube_map_array. Mesa derives both
  from ARB_ES3_1_compatibility (desktop compute, the same 1024 limit) or an ESSL feature
  level Zink does not report; everything else of ES 3.2 is there (OES_geometry_shader,
  OES_tessellation_shader, gpu_shader5, sample_variables, texture_buffer, ...).
Without the option nothing moves: GL 3.0 / ES 3.0 need VK_EXT_transform_feedback.
Zink still warns it has no fallback for fillModeNonSolid and smoothLines (option on), plus
the three stippled line modes without geometryShader (option off).
GL 2.1 scene: OK both settings, pandecode no decode error. GLES 3.1 scene through Zink
(option on): OK, 109 compute / 121 malloc vertex / 89 fragment / 7 write value jobs,
22 suppress-prefetch, no decode error.
`ES_OVERRIDE=3.2 GS_XFB=1 run-shim-zink.sh` on tessellation_geometry_interaction.feedback.*,
.render.passthrough.*, tessellation.user_defined_io.per_vertex.*, geometry_shading.query.*,
tessellation.invariance.primitive_set.* (95): Fail 66, Pass 29, no crash. `--trace` of the 7
feedback cases (tessellation + geometry shader + transform feedback): pandecode-check clean,
171 compute / 25 malloc vertex / 31 write value, 47 suppress-prefetch.

## Exposure after integration

Default: apiVersion 1.4 when the kernel gives the GPU timestamp (1.3 otherwise),
VK_EXT_nested_command_buffer, VK_EXT_ycbcr_2plane_444_formats, VK_EXT_ycbcr_image_arrays,
12-bit YCbCr formats, shaderClipDistance (maxClipDistances 8, maxCombinedClipAndCullDistances 8),
alphaToOne, extendedDynamicState3AlphaToOneEnable.
Behind `panvk_enable_gs_xfb` (v9): VK_EXT_transform_feedback (1 stream, 4 buffers),
VK_EXT_primitives_generated_query, tessellationShader (level 64, patch size 32),
extendedDynamicState2PatchControlPoints, extendedDynamicState3TessellationDomainOrigin, on top
of the first wave's geometryShader and multiViewport.

## Not done / left for the next step

- Transform feedback of a pipeline whose last stage is the tessellation evaluation shader:
  nothing is captured (no passthrough GS behind a TES). Both features are behind the option.
- Primitives generated queries and pipeline statistics do not count tessellated draws without
  a geometry shader.
- shaderCullDistance, fillModeNonSolid (raster-clip's notes), geometryStreams.
- The four integration commits sit where they were found (two after tess, two after zink);
  they were not moved back into their series.
- No relnotes line for shaderClipDistance (the branch had none).
- `runs/` of other engineers (`dxvk-v9-feature-audit-*`, `smoke-zink-1204-*`,
  `zink-validation-*`, `tess-base-baseline`, ...) left alone.

## Device only

Everything the five notes files list, plus what the integration added:
- TES → GS → transform feedback: captured data, and the query counters of each generated draw.
- A tessellated draw dropped by `panlib_tess_gs_setup_jm` (heap full or failed predicate) with a
  prefix-summing geometry shader: the prefix sum finds zero input primitives.
- Clip distances written by a tessellation evaluation shader (clipping.user_defined.*vert_tess*).
- Points captured from a vertex shader without gl_PointSize while rasterizing: point size 1
  from the passthrough GS, fragment inputs at the offsets of the vertex shader's layout.
- Vertex shader with transform feedback and clip distances, rasterized: the clip edge.
- maxComputeWorkGroupInvocations of the G57 (decides GL 4.3 / ES 3.2 through Zink).
