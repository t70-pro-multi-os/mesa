# raster-clip (wave 2) — working notes

Branch `feat/raster-clip`, worktree `wt/raster-clip`, build `build/raster-clip`,
on `feat/integration-all` (`3b3025c1e925`). Nothing ran on hardware; every
result below is from the drm-shim (nothing executes, rendering cases Fail by
construction).

## What is on the branch

1. `panvk: drop the input variables of a geometry shader once its IO is lowered`
   A GS that reads or writes clip distances could not be compiled: NIR
   validation asserted in `create_gs_rast_shader()` (`validate_var_decl`,
   compact `gl_in[].gl_ClipDistance` in a shader whose stage became VERTEX).
   The case was unreachable before because clip distances were not exposed.
   36 `dEQP-VK.clipping.user_defined.*vert_geom*` cases crashed with
   `panvk_enable_gs_xfb=true` until this fix.
2. `panvk/jm: clip against user clip distances in the fragment shader on v9`
   New files `jm/panvk_clip_distance.h`, `jm/panvk_vX_clip_distance.c`. The
   header comment is the design. Summary:
   - no hardware clip planes on v9 (gallium has `clip_planes = 0` too);
   - last pre-raster stage writes CLIP_DIST0/1 as generic varyings (was
     already the case), FS discards on a negative distance;
   - FS compiled with its producer (`next_stage_mask == FRAGMENT`, same test
     the varying layout link uses): static list of distances, no code when the
     producer writes none;
   - FS compiled alone (pipeline libraries; `VK_EXT_shader_object` is not
     exposed by this driver): tests the bits of the new sysval
     `fs.clip_distance_mask`, one branch per varying slot so that an unwritten
     slot is never loaded. Only when `shaderClipDistance` is enabled on the
     device (hashed in `panvk_hash_state` for fragment stages);
   - draw without FS + VS with clip distances: an internal clip-only FS (meta
     cache, key `PANVK_META_OBJECT_KEY_CLIP_DISTANCE_FS`) is put in
     `state.gfx.fs.shader` by `jm_clip_distance_bind_fs()` at the top of
     `jm_draw_prepare()` and removed when the VS stops writing clip distances;
   - `early_fragment_tests` + active clipping: ZS update forced late in the
     DCD (`key->fs_clips`), kill stays early;
   - FS compiled alone, no discard and no sample mask of its own, VS without
     clip distances: the draw treats it as a shader that leaves coverage alone
     (`panvk_fs_clip_is_inert()`, `earlyzs_lut_no_clip`, FPK allowed,
     `fs_required()` on v9);
   - MSAA (added by the review fix): three forms of the test, chosen at
     compile time. (a) state says rasterizationSamples == 1 and it is not
     dynamic: one `demote_if` on the distances at the pixel centre. (b) the
     shader is sample-shaded (`info.fs.uses_sample_shading`): one `demote_if`
     on `interpolateAtSample(gl_SampleID)`. (c) everything else (known
     multisampled, dynamic sample count, FS library without multisample
     state, the clip-only FS): a loop over the set bits of
     `load_sample_mask_in`, `interp_deref_at_sample` of each distance, clipped
     bits cleared in a local mask that is ANDed into FRAG_RESULT_SAMPLE_MASK
     (output created as `int[1]` if the shader has none; if it has one, every
     `store_deref`/`copy_deref` to it is rewritten, because
     `nir_lower_io_vars_to_temporaries` has already run in
     `panvk_preprocess_nir` and a load of the output would become a
     `load_output` the compiler rejects). `fs_is_single_sample(state)` is in
     the state hash (only when shaderClipDistance is enabled).
3. `panvk: expose shaderClipDistance on v9` — `maxClipDistances = 8`,
   `maxCombinedClipAndCullDistances = 8`, `maxCullDistances = 0`.
4. `poly: address clip and cull distances per slot without compact arrays` +
   unit test `poly_nir_passthrough_gs` (suites poly, asahi, panfrost).
   Keeps the AGX form when `compact_arrays` is set.

## Work of the other engineer (branch feat/v9-linked-clip-distance)

- `755d63c2994 panvk: lower clip distances for linked v9 fragment shaders`
  (`nir_lower_clip_fs` when the producer is linked): idea kept, code redone.
  It left FS compiled alone (pipeline libraries) and draws without FS
  unclipped, and early fragment tests wrote depth for clipped fragments.
- `2ed4a1cc308 poly: count packed distance varying slots in passthrough GS`:
  the bug is real (num_slots = number of distances is the compact_arrays
  convention, panfrost reads it as slots). Redone so that the AGX form is
  unchanged (the commit changed it for every driver) and panfrost gets one
  varying per slot with offset 0. Test rewritten (checks both forms).
- `8071542882a poly: cull primitives in raster-only passthrough geometry
  shaders` and the uncommitted panvk changes (`vs_clip/cull_distance_count`
  on `panvk_shader`, `get_raster_passthrough_gs()` in the meta cache,
  `io_lowered` guard in the GS compile path): **left**. Reasons: the culling
  is a conditional emit, which makes the passthrough GS dynamic-count and is
  asserted exclusive with XFB (a VS with XFB and cull distances has no
  path); and the panvk side duplicates the passthrough-GS cache the xfb
  engineer is writing (`panvk_per_arch(get_passthrough_gs)`, per-VS key
  template). Nothing binds the GS at draw time in that diff.

## Not done, and what is missing

### shaderCullDistance
- Needs a geometry stage: culling is per primitive, the FS cannot do it
  exactly (an interpolated "all vertices negative" flag is wrong on shared
  edges), the hardware VS does not see the other vertices.
- Depends on the passthrough-GS binding the xfb branch brings
  (`get_passthrough_gs`, internal GS when no API GS is bound). Do it after
  xfb merges.
- Suggested shape: cull in the **rast variant** only (it knows the primitive
  of a vertex from the static topology; write a position with w < 0 for all
  vertices of a culled primitive, as the layer/viewport replay filter does),
  so the output count stays static and XFB captures the unculled stream. Key
  bit in `poly_passthrough_gs_key`, VS with cull distances compiled with the
  SW variant (`next_stage_mask |= GEOMETRY`).
- With cull distances exposed the FS side needs two more things: the clip
  mask must stay `BITFIELD_MASK(clip_count)` (cull distances follow the clip
  ones in the same slots; already the case), and an FS that declares fewer
  clip distances than its producer and reads gl_CullDistance gets its cull
  indices from its own clip count (`nir_merge_clip_cull_distance_vars` in
  vk_nir): remap them from the producer's count (linked) or the mask (alone).
- `maxCullDistances`/`maxCombinedClipAndCullDistances` = 8.
- Upstream MR !43156 was not read: no git fetch allowed in this task and
  gitlab.freedesktop.org answers the web fetch with its bot wall.

### fillModeNonSolid (+ EDS3 PolygonMode)
Not started. A triangle-to-lines/points passthrough GS is only the first
piece. By the spec the polygon keeps its facing: face culling, front/back
stencil, gl_FrontFacing, depth bias (line/point modes) and the provoking
vertex for flat inputs all follow the triangle, while the hardware sees
lines or points (no facing, cull bits off, depth bias on lines unknown). So
it needs: polygon mode in `poly_passthrough_gs_key` (per topology and mode,
dynamic state → GS picked at draw time), signed-area facing + cull in the
GS (cull mode/front face as sysvals), facing passed to the FS (flat varying)
and `gl_FrontFacing`/two-sided stencil handling, depth bias for the emitted
lines/points [device: does v9 apply depth bias to lines?]. Same dependency on
the xfb passthrough-GS binding.

### Clip distance: known limits
- MSAA: fixed by the review round, the clip edge is per sample (see 2. above).
- An FS with `early_fragment_tests` **and** its own discard, while clipping
  is active: its own discards also stop the late ZS update (spec: they must
  not). Without active clipping it behaves as before. Not fixed: the hardware
  has one coverage word, used by both the late ZS update and blending;
  separating the two kills needs the compiler to keep a second mask for the
  shader's own discards and hand it to BLEND only (shared compiler work).
  The behaviour is stated in `jm/panvk_clip_distance.h`.
- Cost of form (c): one loop iteration per covered sample, up to 8 scalar
  varying loads each (LD_VAR per component: the compact array is loaded per
  element). Possible follow-up: load each slot as one vec4.
- FS compiled alone that has its own discard keeps full "discarding shader"
  cost; one without gets it back only when the VS writes no clip distance.
- Bifrost (v6/v7) and CSF: untouched, feature stays off.

## Depth clamp / depth clip check (plan bullet 4)
Read `jm/panvk_vX_cmd_draw_valhall.c` against the CSF backend: same values.
`PRIMITIVE.low/high_depth_cull` and `DEPTH_STENCIL.depth_cull_enable` =
`vk_rasterization_state_depth_clip_enable()`, `depth_clamp_mode = Bounds`
when clamping, DCD min/max z from `panvk_depth_range()` (viewport or user
clamp range; in the DCD key), zsd/DCD dirty lists contain the four states.
Traces: `clipping.clip_volume.depth_clamp.triangle_fan` (cull off + Bounds,
then cull on + [0,1]), `clip_volume.depth_clip.triangle_list`,
`pipeline.monolithic.depth.depth_clip_control.d32_sfloat_always_viewport_after_dynamic`:
pandecode clean, fields as expected. Nothing to change.

## Test results (shim)
See the structured result of the task for the commands and last lines; the
numbers are repeated at the end of this file.

`notes/wave2/raster-clip-test/` : `pvk-clip.c` (+ shaders, `build.sh`,
`run.sh <builddir> [gpu id]`). 8 monolithic pipelines (VS with 0/2/5/8 clip
distances × FS / no FS / early_fragment_tests FS / FS reading 2 of 5
distances) and 12 pipelines linked from libraries without optimization
(4 VS × 3 FS, FS compiled alone), 22 draws. Since the review round: 8 more
1-sample draws with FS libraries made without multisample state (col, early,
read, and `mask.frag` which writes gl_SampleMask; × VS with 0 and 8
distances), then a second pass on 4-sample targets: 7 monolithic pipelines
(FS, no FS, early, read, own sample mask with and without clip distances,
no clip), 2 with sample shading, and the same 8 library combinations linked
for 4 samples. 47 draws, submitted twice.

## Review round (fixes folded into the commits; tip `3e9127feb16`)

Branch is now `f63b76cb7dc` (unchanged), `bf20b6a5b47` (clip, was
`b4796b79f04`), `5e93aaa3c04` (expose, content unchanged), `3e9127feb16`
(poly, content unchanged, message names 2ed4a1cc308).

1. MAJOR, per-sample clip edge with MSAA: fixed, see "MSAA" under 2. above.
   `clip_is_only_discard` became `clip_is_only_kill` (no discard and no
   sample mask write of the shader's own), `panvk_fs_discards()` became
   `panvk_fs_clip_is_inert()`. With an inert shader: `fs_required()` ignores
   its discard and its FRAG_RESULT_SAMPLE_MASK write, `pack_dcd()` allows FPK,
   uses `earlyzs_lut_no_clip` (can_discard and writes_coverage cleared) and
   leaves `shader_modifies_coverage` off. The feature stays exposed.
2. minor, early_fragment_tests + own discard: not fixed (see known limits),
   behaviour now stated in the header comment; stays on the device list.
3. minor, internal rast variant with count 0: the reviewer's mechanism is not
   what the code does. The `0` passed by `create_shader()` is
   `fs_clip_distances`, the fragment-only parameter. The count of a rast
   variant is read in the GEOMETRY case of `panvk_compile_shader()` from
   `main->info.clip_distance_array_size`; `poly_nir_passthrough_gs()` sets
   that from `key->clip_distance_array_size`, the xfb branch fills the key
   from the vertex shader (`wt/xfb` panvk_vX_shader.c, "key->clip_distance_array_size
   = nir->info.clip_distance_array_size", read only), and
   `nir_shader_gather_info()` keeps it while CLIP_DIST outputs are written.
   No code change. **For the integrator**: when merging with xfb keep the
   `shader->variants[PANVK_GS_VARIANT_RAST].vs.clip_distance_count = ...`
   line at the top of the GEOMETRY case, check that `get_hw_vs()` returns the
   pass-through GS rast variant for an XFB vertex shader (draw-time code keys
   on it: sysval mask, clip-only FS, `fs_clips`), then add a VS-with-XFB +
   clip distances pipeline to `raster-clip-test/pvk-clip.c` and check the
   three draw kinds (linked FS, library FS, no FS).
4. minor, sources in commit messages: both commits reworded.
5. minor, clip-only FS bound for a rasterizer-discard draw: fixed,
   `jm_clip_distance_bind_fs()` is only called when `!draw->skip_raster`. A
   clip-only FS left in `gfx.fs.shader` by an earlier draw stays there over
   such a draw (`fs_required()` is false with rasterizer discard) and is
   taken back by the next draw that rasterizes.

## To verify on device
- Clip distance rendering: `dEQP-VK.clipping.user_defined.clip_distance*`
  (vert, vert_geom with GS on), `complementarity`, and `pvk-clip` images.
- MSAA clip edge: form (c). `load_sample_mask_in` (rasterizer coverage
  preload) as the set of samples to test: the code assumes its bits beyond
  the sample count are clear, or that interpolating at such a sample is
  harmless; with one sample, that bit 0 is set. `interpolateAtSample` with a
  run-time sample index on CLIP_DIST varyings. A sample mask output written
  by a shader that otherwise has none (ATEST/coverage path), on 1 and 4
  samples. No CTS group covers clip distances with MSAA: use pvk-clip's
  second pass (resolve and compare the edge with a 1-sample render).
- Form (b), sample-shaded: `demote_if` on `interpolateAtSample(gl_SampleID)`
  kills only the current sample. With a dynamic sample count of 1 and a
  sample-shaded shader the code assumes gl_SampleID reads 0.
- Inert library FS (VS without clip distances): the shader still writes its
  sample mask (rasterizer coverage unchanged, through the same ATEST path)
  while the DCD says "shader modifies coverage = false", FPK on, ZS update
  early. Assumed harmless; compare images and frame times with and without
  `shaderClipDistance` enabled on the device (CTS enables it everywhere:
  `dEQP-VK.pipeline.fast_linked_library.*` on device is the regression set).
- LD_VAR of CLIP_DIST slots inside a branch in the FS (dynamic path), and the
  internal clip-only FS on a depth-only pass (FS with no colour output:
  coverage path with zero render targets written).
- Force-early kill + force-late update for early_fragment_tests FS while
  clipping (and the documented deviation for its own discards).
- GS writing clip distances (rast variant varyings CLIP_DIST0/1).

## Results at the tip (`3e9127feb16`), shim, G57 unless said otherwise

(The numbers of the first round, tip `82d0ee17bfe`, are in the structured
result of that round; everything below was run again after the fixes.)

- `build.sh`: ninja exit 0, 0 distinct warning lines, at `bf20b6a5b47`
  (second commit) and at the tip. `5e93aaa3c04` was not built on its own: it
  is the second commit plus three constants in panvk_vX_physical_device.c,
  and differs from the tip only by the src/poly files.
- `test.sh`: 13/13. `smoke.sh`: ALL OK. `smoke-gl.sh`: ALL OK.
- Same glob on `wt/integration-all/build` and on `build/raster-clip`, status
  of every case compared:
  - `dEQP-VK.clipping.*` (308): base 24 Fail / 3 Pass / 281 Skip, branch 68
    Fail / 3 Pass / 237 Skip; 44 Skip -> Fail, nothing else; Crash 0.
  - same with `panvk_enable_gs_xfb=true`: base 38 / 5 / 265, branch 118 / 5 /
    185; 80 Skip -> Fail, nothing else; Crash 0.
  - `rasterization.{primitives,culling,polygon_as_large_points,
    primitive_size,provoking_vertex}.*` (361): identical (89 / 6 / 266).
  - `draw.renderpass.depth_clamp.*` (118): identical (78 / 2 / 38).
  - `pipeline.monolithic.extended_dynamic_state.*polygon_mode*` (32):
    identical, all Skip.
  - `FRACTION=20 pipeline.monolithic.multisample.*` (532): identical
    (198 / 1 / 333).
  - `FRACTION=100 pipeline.fast_linked_library.*` (1319): Crash/Timeout 0 on
    both; 4 Fail -> Pass, 2 Pass -> Fail. `FRACTION=100
    pipeline.pipeline_library.*` (1207): Crash/Timeout 0 on both; 12 Pass ->
    Fail (all `stencil.nocolor`). The 18 flipped cases run alone, twice, on
    each build: the same 17 Pass / 1 Fail four times. They flip with the
    order and load of the run, not with the build.
- `caselists/baseline.txt` (19 953) at the tip: Crash 138 / Fail 7369 / Pass
  1065 / Skip 11378 / Timeout 3. Crash classes: 104 shim:query-never-available,
  18 shim:device-lost, 6 shim:no-dmabuf-export, 10 runner:unparsed-result,
  3 timeout (`spirv_assembly.constant_data...262128_comp`, two
  `texture.explicit_lod.2d.sizes.*`; machine load average was above 40);
  **no DRIVER class**. run-shim.sh exits 1 ("new crashes 36") because it
  compares with `baseline/results.csv` of the old base. Against
  `runs/tess-base-baseline` (integration-all build): 44 Skip -> Fail
  (clipping), 30 cases to Crash/Timeout (22 `fragment_operations.occlusion_query`,
  6 `query_pool.discard`, 2 `texture.explicit_lod.2d.sizes`), 11 Crash ->
  Fail/Pass, 11 Pass -> Fail, 30 Fail -> Pass. Those three groups run alone
  (`fragment_operations.occlusion_query.*`, `query_pool.discard.*`,
  `texture.explicit_lod.2d.sizes.*`, 384 cases) give 81 Crash / 159 Fail /
  144 Skip on both builds, every case the same, no timeout.
- Traces: `clipping.user_defined.clip_distance.vert.8_fragmentshader_read`,
  `clip_distance_dynamic_index.vert.5`, and with GS on
  `clip_distance.vert_geom.8_fragmentshader_read`: "pandecode-check: clean".
- `raster-clip-test/run.sh build/raster-clip`: `pvk-clip: OK`, 94
  MALLOC_VERTEX / 4 Fragment / 2 Compute jobs. pandecode-check lists
  `A:/C: XXX: INVALID` 16 times each (disabled blend descriptor of the
  clip-only FS, same descriptor the base writes for any FS without colour
  output; the base lists 24 of each for this program as G52). DCD flags in
  the first submit: 1-sample pass 21 draws FPK off / kill Force Early /
  update Force Late / modifies coverage, 9 draws FPK on / Early / Early /
  coverage untouched (VS without clip distances, the three library FS
  without sample mask of their own included); 4-sample pass 11 + 2
  (evaluate per sample) clipping or own-sample-mask draws, 4 inert draws.
  NIR of the shaders (`PANVK_DEBUG=nir`): 8 `demote_if` (forms a and b), 2
  `load_sample_id`, 9 shaders with the `load_sample_mask_in` loop.
  On `wt/integration-all/build`, as G610 (a867) and as G52 (7212), where the
  feature is off: OK; clean on the first two, G52 equal to its base.
