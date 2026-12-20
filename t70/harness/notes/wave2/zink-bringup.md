# zink-bringup (wave 2) — notes

Branch `feat/zink-bringup`, worktree `wt/zink-bringup`, build `build/zink-bringup`
(`-Dgallium-drivers=panfrost,zink`), started from `feat/integration-all` `3b3025c1e925`.
Everything below ran on the drm-shim (nothing executes there) on 2026-12-04.

## What the other engineer left

- `wt/zink-validation`: detached at `3b3025c1e925`, clean, no commits; only a
  panfrost,zink build. Not modified. Used as the "base with Zink" build.
- `smoke-zink.sh` (27 lines: egl-info for es/gl + gles-smoke when ES >= 3.1) and
  `smoke/egl-info.c`. Sound but silent on failure (`set -e` + `grep -q`) and with no
  requirement table. Rewritten in place (same name), `egl-info.c` extended with the
  limits `version.c` reads.
- No commits by "Codex"/"t70 port" on this branch.

## Harness (in the work area, not in Mesa)

- `smoke-zink.sh <build>`: versions with/without `panvk_enable_gs_xfb`, requirement
  table (`smoke/zink-req.py`, parsed from `src/mesa/main/version.c`), desktop GL 2.1
  scene (`smoke/gl21-zink.c`, llvmpipe reference + Zink traced + pandecode), GLES 3.1
  scene once ES reaches 3.1. Ends "smoke-zink.sh: ALL OK".
- `run-shim-zink.sh`: deqp-runner for dEQP-GLES*/KHR-GLES* through Zink;
  `ES_OVERRIDE=3.x` (+ forced `EXT_transform_feedback` flag) runs packages above the
  version reached; `GS_XFB=1`; `SKIP=`; `--trace`.
- README.md: new section "Zink on PanVK on the shim".
- The shim poses as panfrost 1.1 by default (no GPU timestamp). The Zink scripts use
  `PAN_SHIM_DRIVER_MINOR=5`; 6 (the tablet's kernel) cannot be posed: PanVK then
  requires GET_PARAM 43/44, which the shim does not answer (assert in
  `panfrost_query_raw`). Shim limitation, not a driver bug.

## What Zink reaches on feat/integration-all (and on this branch: same)

| | ES | desktop GL |
|---|---|---|
| defaults | OpenGL ES 2.0 | 2.1 |
| `panvk_enable_gs_xfb=true` | OpenGL ES 2.0 | 2.1 |

Renderer `zink Vulkan 1.3(Mali-G57 MC4 (MESA_PANVK))`. No "base Zink requirements"
warning at screen creation.

Blockers per version, from Mesa's own computation (`smoke-zink.sh`, panfrost 1.5,
shim reports 256 threads per workgroup):

| Version | Still lacks | PanVK feature |
|---|---|---|
| GL 3.0, ES 3.0 | EXT_transform_feedback | VK_EXT_transform_feedback (this wave's `xfb`) |
| GL 3.1, 3.2, ES 3.1 | nothing more | (version.c does not ask for geometry shaders at 3.2; Zink's profile does: geometryShader, shaderTessellationAndGeometryPointSize, behind `panvk_enable_gs_xfb`) |
| GL 3.3 | nothing more with panfrost >= 1.3; ARB_timer_query on panfrost 1.1 | timestampComputeAndGraphics / timestampValidBits |
| GL 4.0 | ARB_tessellation_shader, ARB_transform_feedback2/3 | tessellationShader (`tess`), xfb |
| GL 4.1 | ARB_viewport_array | multiViewport + maxViewports >= 16 (behind `panvk_enable_gs_xfb`) |
| GL 4.2 | ARB_transform_feedback_instanced | xfb |
| GL 4.3 | ARB_compute_shader, ARB_fragment_layer_viewport | maxComputeWorkGroupInvocations >= 1024 (shim: 256; real G57 value unknown), multiViewport |
| GL 4.4 | ARB_enhanced_layouts | xfb |
| GL 4.5 | ARB_ES3_1_compatibility, ARB_cull_distance | compute 1024 again, shaderCullDistance (`raster-clip`) |
| GL 4.6 | ARB_transform_feedback_overflow_query | xfb |
| ES 3.2 | OES_geometry_shader, ARB_tessellation_shader, OES_texture_cube_map_array, OES_primitive_bounding_box | geometryShader, tessellationShader; the last two follow from GS + ES 3.1 |

Expected after integration (to be measured again with `smoke-zink.sh` on the integrated
branch, both settings of the driconf):
- xfb only: GL 3.3 / ES 3.1 (GL 3.3 needs the GPU timestamp: panfrost >= 1.3).
- xfb + tess (+ `panvk_enable_gs_xfb` for GS and viewports): GL 4.2 / ES 3.2.
- GL 4.3+ additionally needs maxComputeWorkGroupInvocations >= 1024; GL 4.5+ needs
  shaderCullDistance. GL 4.6 has nothing of its own left after xfb.

What the version string hides (Zink exposes the version anyway and renders wrongly):
- fillModeNonSolid (raster-clip), smoothLines, stippled lines (Zink emulates stipple
  with a geometry shader when geometryShader is there), shaderClipDistance (Zink
  lowers it to a fragment discard), alphaToOne (now exposed, see below).
- The full comparison with `VP_ZINK_requirements.json` is in
  `docs/panvk/dxvk-feature-audit.md`.

Zink-known extensions PanVK v9 does not have (from `zink_device_info.py` vs vulkaninfo):
VK_EXT_transform_feedback, VK_EXT_primitives_generated_query, VK_EXT_multi_draw,
VK_EXT_primitive_restart_index (v9 has no explicit restart index: the Primitive word
only has a restart bool), VK_EXT_shader_viewport_index_layer (name only: Zink also
accepts the 1.2 features), VK_EXT_sampler_filter_minmax, VK_EXT_legacy_vertex_attributes,
VK_EXT_blend_operation_advanced, VK_EXT_sample_locations, VK_EXT_post_depth_coverage,
VK_EXT_fragment_shader_interlock, VK_EXT_shader_object, VK_KHR_device_address_commands,
VK_EXT_vertex_address_binding_unrestricted, VK_NV_compute_shader_derivatives,
VK_EXT_mesh_shader, VK_EXT_memory_priority, VK_EXT_pageable_device_local_memory,
VK_EXT_external_memory_host, VK_EXT_pci_bus_info.

## Commits (all author/committer lexia lim)

1. `zink: keep texture limits within pipe_resource's 16-bit fields` — PanVK reports
   maxImageDimension3D = maxImageArrayLayers = 65536; `depth0`/`array_size` are
   uint16_t. Found by `dEQP-GLES31.functional.shaders.builtin_functions.texture_size.samples_*_texture*_2d_array`
   (assert in `vk_image_view_init`:
   view of 65536 layers on a 1-layer image) and by a 3D texture of depth 65536
   (`st_texture_create: depth0 > 0`). After: MAX_3D_TEXTURE_SIZE 32768,
   MAX_ARRAY_TEXTURE_LAYERS 65535, both textures create, attach and clear.
2. `nir/lower_clip: find the fragment entrypoint by its flag` — Zink's fallback for a
   driver without shaderClipDistance crashed on every draw with a user clip plane
   (strcmp of a NULL function name: Zink's NIR is stripped). Found by the GL 2.1
   scene. Shared NIR code: smoke-gl.sh rerun.
3. `panvk: expose alphaToOne` — the blend-shader implementation was already in the
   tree (upstream MR !31194) with the feature bit off. alphaToOne and
   extendedDynamicState3AlphaToOneEnable on every architecture (the code is shared).
   gdb on the GL 2.1 scene: 3 `get_blend_shader()` calls with `alpha_to_one = 1`
   (the three MSAA draws), 1 for the logic op.

## Runs

Zink through PanVK (`run-shim-zink.sh`; the base with Zink is `build/zink-validation`):
- `dEQP-GLES2.*,KHR-GLES2.*` complete, ES 2.0 as reached, 17638 cases. Base: Pass 3199,
  Fail 14301, Skip 117, Warn 3, Flake 18, Crash 0. Tip: Crash 0; 24 status changes, all
  among Pass/Fail/Flake of rendering cases in both directions (8 Flake -> Pass,
  8 Flake -> Fail, 5 Pass -> Flake, 2 Fail -> Flake, 1 Pass -> Fail); the Pass -> Fail
  and three of the Pass -> Flake cases rerun alone Pass on both builds (readbacks of
  memory nothing wrote).
- `dEQP-GLES3.*,KHR-GLES3.*` every 3rd, ES forced to 3.0, transform feedback groups
  skipped (first two commits not yet in): 17092 cases, Pass 3378, Fail 12779, Skip 564,
  Warn 362, Flake 9, Crash 0.
- `dEQP-GLES31.*,KHR-GLES31.*` every 2nd, ES forced to 3.1, `panvk_enable_gs_xfb`
  (before the fixes): 20952 cases, 19 crashes: 4 the array-layer assert
  (`texture_size.samples_*_2d_array`, fixed by commit 1), 3 primitives-generated
  queries (`begin_vk_query_indexed`: Zink without xfb), 8 segfaults inside glcts
  (`KHR-GLES31.core.vertex_attrib_binding.basic-input*` and
  `shader_image_size.*-vs-*`: the test maps a feedback buffer that does not exist),
  4 `draw_indirect.random.*` (order dependent, Fail alone: `pipe_buffer_map_range`
  on an indirect buffer whose upload never executed). None is in PanVK.
- At the tip: `dEQP-GLES31.*,KHR-GLES31.*,KHR-GLES32.*` complete, ES forced to 3.2,
  `panvk_enable_gs_xfb`, skip `.*(transform_feedback|tessellation|primitives_generated|tess_|_tess|patch).*`:
  43308 cases, Pass 9631, Fail 27604, Skip 5459, Warn 385, Flake 199, Crash 30:
  20 glcts-internal segfaults (vertex_attrib_binding, shader_image_size, as above),
  8 `draw_indirect.*` (6 `pipe_buffer_map_range` asserts, 2 segfaults; `random.40` and
  `draw_elements_indirect.line_loop.single_attribute` rerun alone do not crash),
  2 `KHR-GLES3{1,2}.core.geometry_shader.input.gl_in_array_contents` (the test captures
  with transform feedback; spirv_to_nir reports the unsupported TransformFeedback
  capability and the compiler then meets `ro_to_rw_poly`: gone once xfb is there).
  The four `texture_size.samples_*_2d_array` cases no longer crash. No crash in PanVK
  code that is PanVK's own doing.
- `run-shim-zink.sh --trace` on
  `dEQP-GLES2.functional.fragment_ops.blend.equation_src_func_dst_func.add_src_alpha_one_minus_src_alpha`:
  "pandecode-check: clean".
- `smoke-zink.sh build/zink-bringup`: ALL OK. GL 2.1 scene: reference OK; through Zink
  OK with both settings; trace 172 dumps (105 compute / 67 fragment / 128 malloc vertex
  / 9 write value jobs, 3 suppress-prefetch) and with GS 171 dumps (204 / 67 / 128 / 9,
  5 suppress-prefetch), no decode error. On `build/zink-validation` (the base) the scene
  segfaults in `nir_lower_clip_fs`.

Vulkan:
- `dEQP-VK.*alpha_to_one*` (484 cases): base Fail 15 / Skip 469; branch Fail 120 /
  Skip 364, 105 Skip -> Fail (they run now and fail by construction), 0 Crash,
  worse than base 0.
- `run-shim.sh --trace` on `pipeline.monolithic.multisample.alpha_to_one.samples_4`,
  `extended_dynamic_state.two_draws_dynamic.{multi,single}_sample_alpha_to_one_enable`:
  no `// XXX` decode error; the blend descriptor is in shader mode. pandecode-check.sh
  reports "INVALID ENUM VALUES" for `A:`/`C:` (equation words of a shader-mode blend
  descriptor, zero) and the fixed-function conversion word of the same descriptor;
  both also appear for logic-op blend shaders on the base (other engineers' traces
  show them too). smoke-zink.sh filters exactly these three prints.

- The same glob restricted to `pipeline.monolithic` as G52 (v7) and G610 (v10), 108
  cases: v7 base Fail 5 / Skip 103, branch Fail 40 / Skip 68; v10 base Fail 5 / Skip 103,
  branch Fail 42 / Skip 66; 0 Crash on both.
- `caselists/baseline.txt` (19953 cases) on `wt/integration-all/build` and on the tip
  build: both Pass 1047, Fail 7361, Skip 11422, Crash 121, Timeout 2; every case has
  the same status on both. Crash classes on both: 87 shim:query-never-available,
  18 shim:device-lost, 6 shim:no-dmabuf-export, 10 runner:unparsed-result, 2 timeout
  (`spirv_assembly.constant_data`), no `DRIVER:` class. (run-shim.sh's own "worse than
  the base build" compares with the baseline of `panvk-v9`, which is older than
  feat/integration-all, and is not meaningful here.)
- `build.sh`: first build of the worktree: 2 warning lines, the base's Rust warning and
  `VA_DISPLAY_ANDROID is deprecated` from the VA frontend that `-Dgallium-drivers=...,zink`
  pulls in (not code of this branch); the incremental builds of each commit and of the
  tip: 0 warning lines.
- `test.sh`: 12/12. `smoke.sh`: ALL OK. `smoke-gl.sh`: ALL OK.

## To verify on the device

- alphaToOne pixels: `dEQP-VK.pipeline.monolithic.multisample.alpha_to_one.*` and
  `dEQP-VK.pipeline.monolithic.extended_dynamic_state.*alpha_to_one*` must pass
  (alpha replaced after alpha-to-coverage took the original alpha).
- `vulkaninfo | grep maxComputeWorkGroupInvocations` on the tablet: >= 1024 opens
  GL 4.3 (ARB_compute_shader) for Zink; below it PanVK has to split large workgroups.
- Zink version strings on the real kernel (panfrost 1.6): `smoke/egl-info` with
  `MESA_LOADER_DRIVER_OVERRIDE=zink`.
- Any Zink rendering at all (glmark2/Zink, a GTK app): nothing was drawn here.
- Kopper/Wayland presentation with Zink (needs `-Dplatforms=wayland`, the `wsi` work).

## Not done

- GL 3.0+ itself: waits for xfb; measure again on the integrated branch.
- smoothLines (VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH): no hardware antialiased
  lines; needs a coverage-in-shader implementation. Zink has no fallback.
- stippled lines in PanVK: Zink emulates with a GS when geometryShader is exposed.
- maxComputeWorkGroupInvocations >= 1024 when the hardware limit is lower (splitting a
  workgroup is not possible in general; first read the real limit).
- VK_EXT_multi_draw (Zink uses it for GL multi-draws; pure CPU saving).
- piglit is not installed on the builder; the GL 2.1 scene stands in for it. dEQP has
  no desktop GL package below 3.0.

## Review fixes (2026-12-05)

History rewritten (unpushed branch); tip `1099bd7a488`, four commits:
`5d1277dabc4` zink limits, `8e55142f519` nir/lower_clip, `d66c606d63c` (new)
`panvk: keep fixed-function blending when alpha to one is not observable`,
`1099bd7a488` `panvk: expose alphaToOne` (was `ceddf31f2fb`; same diff, first paragraph
of the message now names `ef2bb4728fe`).

### Finding 1: alpha to one forces a blend shader everywhere (performance)

Done in `d66c606d63c` (`panvk_vX_blend.c`, compiled for every arch):
- pure integer target: no alpha-to-one shader (the shader left integer sources alone);
- alpha not stored (format without alpha channel, or alpha write masked): SRC_ALPHA /
  ONE_MINUS_SRC_ALPHA in the RGB factors folded to ONE / ZERO, then the usual
  fixed-function checks. SRC_ALPHA_SATURATE and SRC1_ALPHA / ONE_MINUS_SRC1_ALPHA keep
  the shader: folding SATURATE to ONE_MINUS_DST_ALPHA is only right for a clamped
  destination alpha, and for the second source I did not want to bake in a reading of
  the specification (the existing shader also sets src1 alpha to one; the Vulkan text
  speaks of the Location 0 / Index 0 output only).
- unchanged: a target that stores alpha (the usual RGBA8 MSAA + alpha-to-coverage +
  alpha-to-one case) still gets the blend shader and so per-sample shading.

Remaining work, NOT done (reviewer item 3), to measure on the device:
- A fragment-shader path that writes alpha = 1 after the ATEST, so blending stays
  fixed function and `evaluate_per_sample` is not forced. alphaToOne is dynamic state
  for Zink (EDS3), and PanVK has one fragment-shader variant per shader: this needs
  either on-demand fragment variants keyed on dynamic state or a push-uniform select on
  every colour write (a cost for every shader, for a state almost nobody sets). The
  fixed-function unit cannot produce a constant alpha of one by itself (no "one"
  operand in the equation), and the "Alpha To One" bit of the Blend descriptor does not
  work on Bifrost/Valhall (008a17da601).
- Per-sample shading is forced by any MSAA blend shader because the shader reads the
  tile buffer per sample. A blend shader whose equation does not read the destination
  (alpha to one with blending off) might not need it; whether a blend shader run once
  per pixel stores to all covered samples is a hardware behaviour to check on the G57
  first.
- The same cost exists in the GL driver (`pan_context.c` `panfrost_get_blend`: shader
  for every target under alpha to one); not touched here.
- Device measurement: an MSAA RGBA8 scene with alpha-to-coverage + alpha-to-one, blob
  against Mesa, and the same with an RGB565 / alpha-masked target (the new
  fixed-function path).
- Specification doubt left as it was: the blend shader replaces alpha on every render
  target and on the second source; Vulkan defines alpha to one for the Location 0 /
  Index 0 output.

Checks: gdb on the GL 2.1 scene (`smoke/gl21-zink.c`, extended with an alpha-to-one
draw whose alpha write is masked, blend SRC_ALPHA / ONE_MINUS_SRC_ALPHA):
`panvk_v9_blend_emit_descs` under alpha to one 4 times, `get_blend_shader` 3 times with
alpha_to_one (the three draws that store alpha), none for the masked draw. CTS has no
alpha-to-one case on an integer, alpha-less or alpha-masked target that I found, so
the new path is exercised only by that scene.

### Finding 2: run directories left under runs/

`runs/smoke-zink-1204-204605`, `runs/smoke-zink-1204-204910`,
`runs/zink-validation-1204-203831`, `runs/zink-validation-1204-203851` are NOT mine:
they were written 20:38-20:49, the `zink-bringup` worktree and branch were created at
22:03, and their layout (es.log / gl.log / gles-smoke.log, egl-info-*.stdout,
status.txt) is that of the other engineer's original smoke-zink.sh and of a validation
script on `build/zink-validation`. Left in place for the integrator, like
`wt/zink-validation` and `build/zink-validation`.

### Finding 3: source of the blend-shader path

Reworded as suggested.

### Runs at the new tip (shim)

- build.sh: ninja exit 0, 0 warning lines (at `d66c606d63c` and at the tip).
- test.sh 12/12; smoke.sh ALL OK; smoke-gl.sh ALL OK; smoke-zink.sh ALL OK (ES 2.0 |
  GL 2.1 both settings; scene OK, 172 / 171 dumps, no decode error).
- `dEQP-VK.*alpha_to_one*` (484): tip Fail 120 / Skip 364 / Crash 0; base Fail 15 /
  Skip 469; 105 Skip -> Fail, nothing else. v7 (pipeline.monolithic, 108): Fail 40 /
  Skip 68 / Crash 0; v10: Fail 42 / Skip 66 / Crash 0.
- `pipeline.monolithic.{multisample.*,blend.*,color_write_enable*}` every 10th (2345):
  tip Pass 5 / Fail 1525 / Skip 815, base Pass 5 / Fail 1523 / Skip 817, Crash 0 both;
  the 2 changes are alpha-to-one cases that now run.
- `--trace` of `multisample.alpha_to_one.samples_4`: no decode error; the same
  shader-mode blend descriptor prints as before (A:/C:/Format).
- The Zink dEQP-GLES runs and the 20k-case baseline list were not repeated: the new
  commit only acts when alpha to one is enabled.
