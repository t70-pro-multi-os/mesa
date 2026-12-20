# xfb — VK_EXT_transform_feedback, VK_EXT_primitives_generated_query (MV-03)

Branch `feat/xfb`, worktree `wt/xfb`, 8 commits on `feat/integration-all`
(`3b3025c1e925`). Nothing pushed. Everything below ran on the drm-shim only.

## What the other engineer left, and what became of it

Uncommitted changes in 8 files (no commits). Read in full before touching.

| Piece | Verdict |
|---|---|
| `poly_gs_setup_indirect_byte_count()` unsigned underflow fix | Correct (the `MAX2(0, int - uint)` clamp never applied). Kept, own commit. |
| Prefix sum without the 32-lane assumption | Correct for "no more subgroups than lanes". Kept, own commit. Needed for Mali (16 lanes). |
| Passthrough GS keeps `xfb_info` when only `buffers_written` is set | Kept, own commit. |
| XFB as a compute variant of the GS (`poly_nir_lower_gs_with_xfb`) | Right idea (a Mali hardware vertex stage can't have the stores), kept the design. Rewritten on top of the original file to make the diff small: the forwarding loop is no longer re-indented, the compute setup is a helper, the API is `poly_nir_lower_gs_xfb_cs()`. **Bug fixed**: `nir_opt_dce` ran while `rs.instance_id`/`primitive_id`/`output_id`/`stream` had no uses yet, then the XFB stores were built from freed SSA defs (`nir_builder` bit-size assert / SIGABRT in every GS+XFB compile: 729 asserts + 76 aborts in the first primitives_generated_query sample, 207 in fuzz). The IDs now go through local variables across the DCE. Also: gl_PointSize was kept in the *rasterization* shader for non-point GS whenever XFB was requested, which changed Honeykrisp's shader; now only the compute variant keeps it. |
| panvk: XFB variant slot, `ro_to_rw_poly`, key of the passthrough GS saved in the VS, device cache | Kept. Changed: wrong include (`util/u_prim.h`, did not build), cache key now includes the varying layout of the hardware VS variant, the rasterization variant of the passthrough GS is compiled with that layout (stores remapped to its slot indices), names/comments. |
| Everything at command level (state, begin/end, chain stages, queries, exposure) | Did not exist. Written here. |

## Design in one page

- Shaders: `poly_nir_lower_gs_xfb_cs()` gives a 5th GS variant (`PANVK_GS_VARIANT_XFB`): the rasterization shader as a compute shader, grid = (vertices or indices, instances) of the rasterization draw, reads the index buffer itself for indexed shapes, skips restart indices, only XFB stores left.
- VS-only pipelines: passthrough GS (`poly_nir_passthrough_gs`) built at draw time, cached on the device (as Honeykrisp). Bound by `jm_xfb_bind_passthrough_gs()` at the top of every draw entry point **only while transform feedback is active** (Honeykrisp binds it whenever the VS has XFB outputs; here inactive XFB keeps the plain hardware VS path, which is the cheap one).
- State: `cmdbuf->state.xfb` = bound buffers + `offsets` (GPU memory, 4 x u32, allocated at Begin). Begin = kernel `panlib_xfb_load_offsets` (counter buffers or zero), End = `panlib_xfb_store_offsets`. Both with job barrier.
- Chain (jm/panvk_cmd_poly.h has the picture): SW VS -> [zero counts, count variant] -> [panlib_gs_prefix_sum] -> pre-GS (barrier) -> GS main -> XFB variant -> [query add jobs] -> draw.
- Queries: pre-GS adds to `prims_generated_counter[s]` (primitives generated, or "needed" of an XFB query) and `xfb_prims_generated_counter[s]` (XFB "written"). When both a PG query and an XFB query are active on a stream, scratch word + two `panlib_query_add` jobs. Without a GS stage, primitives generated = IA primitives (second pass of the draw statistics counting).
- `vkCmdDrawIndirectByteCountEXT`: kernel `panlib_xfb_byte_count_draw` writes a `VkDrawIndirectCommand`, then an ordinary indirect draw that waits for it (`panvk_jm_draw::dep_batch/dep`; in a poly chain through `batch->poly.last_job`).
- Foundation change: a chain whose first job is the heap reset lost its dependency on the previous job (the reset waits for nothing). The kernel after the reset now also waits for it (`heap_reset_dep`, dependency slot 1 of the kernel). Needed for the byte count draw, tightens ordering of other GPU-sized chains.
- `jm_draw_prepare()`: a hardware vertex stage without position shader (XFB-only shaders, e.g. the whole `transform_feedback.fuzz` group) used to drop the draw; it is now a draw with rasterization skipped when it captures or counts.
- `PANVK_JM_POLY_MAX_PRE_RASTER_JOBS` 16 -> 32 (longest chain 23).

## Exposed (v9, only with `panvk_enable_gs_xfb=true`)

- `VK_EXT_transform_feedback`: `transformFeedback`, streams 1, buffers 4 (blob values), buffer size 2^32-1, stream/buffer data size and stride 512, `transformFeedbackQueries`, `transformFeedbackDraw`. `geometryStreams` = false, `transformFeedbackStreamsLinesTriangles` = false, `transformFeedbackRasterizationStreamSelect` = false.
- `VK_EXT_primitives_generated_query`: `primitivesGeneratedQuery`, `...WithRasterizerDiscard`; `...WithNonZeroStreams` = false.
- Default (option off): nothing changes; the extensions are absent.
- `transformFeedbackPreservesProvokingVertex` left false (unchanged).

## Not done

- No default exposure: stays behind the option until the poly chain is confirmed on the device (same gate as geometryShader).
- `geometryStreams` (multi-stream): the plumbing is per stream (4), but `poly.rasterization_stream` is never set and nothing multi-stream was exercised. Blob has 1 stream, so not a parity gap.
- CSF (v10+) untouched: the XFB variant slot exists there but is never compiled (`poly_nir_lower_gs` path).
- Tessellation + XFB (no tessellation yet).
- Blob shortcuts from the ticket (skip prefix sum when counts are static is inherent in src/poly; "attribute -> attribute copy" single job for VS-only XFB) not implemented: VS-only XFB costs SW VS + pre-GS + XFB variant (+ GS main when the passthrough shape is dynamic) per draw.
- Byte count draw: one extra job + an indirect draw; not folded into the setup kernel (`poly_gs_setup_indirect_byte_count` unused).
- The olivia/mesa `panvk/xfb-queries` branch named by the plan could not be read (no fetch allowed); nothing is taken from it. Honeykrisp and libagx are the cited models.
- Passthrough GS cache grows for the life of the device (one entry per VS key x primitive class x varying layout).

## Tests (shim; see the structured result for last lines)

See "Results" at the end of this file.

## To verify on the device

- XFB stores from a COMPUTE job into application buffers, and that pre-GS (barrier) ordering really serializes the offset updates between draws.
- `panlib_gs_prefix_sum`: 256-wide workgroups, 16 subgroups x 16 lanes, shared memory (WLS) in a render batch; `sub_group_broadcast` with dynamic lane.
- Reads/writes at `PAN_SHADER_OOB_ADDRESS` by the pre-GS kernel for unused counters (already assumed by the statistics code).
- Counter buffers written byte-wise by `panlib_xfb_store_offsets`, read by a later `panlib_xfb_byte_count_draw` in the same chain.
- Varying layout: FS linked against the hardware VS variant, drawn with the rasterization variant of the passthrough GS (same layout by construction; pixels unverified).
- XFB + rasterization of the same draw (captured data and rendering both right), winding/provoking vertex of captured strips and fans, `transformFeedbackPreservesProvokingVertex` could become true if the device agrees.
- dEQP-VK.transform_feedback.*, primitives_generated_query.*, conditional_rendering.transform_feedback.* on hardware.
- Cost of VS-only XFB per draw versus the blob (kbase trace 7 in the ticket).

## Results (tip `d684939b2ca`, shim, G57)

- `build.sh wt/xfb build/xfb`: "ninja exit 0, 0 distinct warning line(s) in this run". Each of the 8 commits built on its own in a temporary checkout (7 intermediate + tip), all exit 0.
- `test.sh`: Ok 12, Fail 0. `smoke.sh`: "smoke.sh: ALL OK". `smoke-gl.sh`: "smoke-gl.sh: ALL OK".
- With `panvk_enable_gs_xfb=true`, tip vs `wt/integration-all/build` (which skips every case of these groups):
  - `dEQP-VK.transform_feedback.simple.*` FRACTION=6 (1317): Pass 144, Fail 109, Skip 978, Crash 86, all 86 `shim:device-lost` (query wait on the shim).
  - `dEQP-VK.transform_feedback.fuzz.*` FRACTION=4 (542): Fail 197, Skip 345, Crash 0.
  - `dEQP-VK.transform_feedback.primitives_generated_query.*` FRACTION=100 (1079): Fail 234, Skip 557, Crash 288, all `shim:device-lost`.
  - primitive_restart + conditional_rendering.transform_feedback + rasterization.provoking_vertex.transform_feedback + geometry + dgc xfb (256): Fail 193, Skip 63, Crash 0. Against the base: 4 Skip -> Fail (primitive_restart), every other case the same status (the 200 geometry cases included). conditional_rendering.transform_feedback needs geometryStreams: NotSupported.
  - No `DRIVER:` crash class anywhere. Status changes are only Skip -> Fail / Pass / Crash(shim:device-lost).
- Default options: `caselists/baseline.txt` (19 953) on tip and on the base build, same run settings (NO_SLOT=1 JOBS=3): Pass 1034, Fail 7382, Skip 11422, Crash 113, Timeout 2 on both, **every case the same status** (join of the two results.csv: 0 differences).
- Not rerun at the tip: baseline.txt with the option on (GS regression is covered by the geometry group above only), `dEQP-VK.query_pool.statistics_query.*` (all Skip on both builds: pipelineStatisticsQuery is off).
- pandecode (`run-shim.sh --trace`), all "pandecode-check: clean": simple.basic_4_512 (16 compute), simple.draw_indirect_counter_resubmit (byte count draws: 224 compute, 32 malloc vertex, 16 write value, 64 suppress-prefetch), simple.winding_triangle_strip_6_ptsz, simple.resume_*, simple.query_line_list_with_adjacency_*, simple.draw_indirect_beginqueryindexed_*, primitive_restart.dynamic_* (GPU-sized chain: 18 compute, 8 suppress-prefetch), fuzz.2_level_array.float.geometry (GS + XFB), fuzz.random_vertex.basic_types.37 (VS without position), primitives_generated_query ... geom.xfb.no_rast ... (8 compute, 9 write value).
- Found by the runs and fixed before the final ones: the DCE/dangling-ID bug in the XFB variant, store bases not matching the borrowed varying layout (`pan_nir_lower_vs_outputs` assert), draws without a position shader being dropped.
- Queue contention: the two shim slots were shared with several other runs, so the final feature runs used NO_SLOT=1 JOBS=3 and smaller fractions than the first rounds (first rounds, before the last three fixes: simple FRACTION=3 2633 cases, fuzz FRACTION=2 1084, pgq FRACTION=50 2158).

## Review fixes (tip `6e951efcbd0`, replaces `d684939b2ca`)

History rewritten (unpushed): fixups folded, one new commit. Commits now:
`4eff68f2ff2`, `f85c935a582`, `6a61f87041b`, `311da97c40f` (unchanged), `0cd60a0a573` poly: size transform feedback buffers of 2 GiB and more correctly (new), `7a264f4afdf` libpan kernels, `71bf542f6f6` panvk shaders, `4986d8bd946` panvk/jm implement, `6e951efcbd0` expose.

- major, buffer size: fixed in src/poly (`setup_xfb_buffer()`): end of buffer and end of capture compared as 64-bit, room saturated to 32 bits, division stays 32-bit. `maxTransformFeedbackBufferSize` stays UINT32_MAX. Same result as before for every size below 2 GiB (Honeykrisp and asahi GL share this code).
- major, prefix sum after a failed predicate: `panlib_gs_setup_indirect_jm` writes `gp->input_primitives = 0` in the predicate-fail branch, so the unpatched `panlib_gs_prefix_sum` reads and writes nothing. Kernel comments updated. Checked the other unpatched jobs of the chain on the same path: the zero jobs write chain-owned words, and the scratch word of the shared primitive counter is zeroed every run, so the two `panlib_query_add` jobs add 0.
- minor, 32-bit accumulation: documented as an assumption in the comment of `poly_prepare_pre_gs()` (a counter the kernel is given the report of stays below 2^32 per query). Not routed through the scratch word: that costs one more job per active counter and draw. Still a difference between the two paths; device/blob comparison could decide.
- minor, varying layout fallback: removed. A passthrough GS whose rasterization layout is not a subset of the hardware VS layout asserts, and in release builds fails the compile (VK_ERROR_UNKNOWN), so `get_passthrough_gs()` returns NULL and the draw records an error.
- minor, deserialization: the passthrough key size is checked against `sizeof(struct poly_passthrough_gs_key)` and `poly_passthrough_gs_key_size(output_count)`; mismatch -> VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT. The contents of the key (xfb_info fields) are not validated further, like the rest of a shader binary.
- minor, features table order: the two blocks moved below `.primitiveTopologyPatchListRestart`.
- minor, commit message of the implement commit: reworded ("so far", "now").

Results at the new tip (shim, G57):
- build.sh: ninja exit 0, 0 warning lines. The four rewritten intermediate commits built one by one in a temporary worktree (removed): all ninja exit 0, only the base Rust warning.
- test.sh: Ok 12, Fail 0. smoke.sh: ALL OK. smoke-gl.sh: ALL OK.
- With `panvk_enable_gs_xfb=true`, default slots, JOBS=4, base = wt/integration-all/build with the same option:
  - simple FRACTION=6 (1317): base all Skip; tip Pass 168, Fail 83, Skip 978, Crash 88 (all shim:device-lost).
  - fuzz FRACTION=4 (542): base all Skip; tip Fail 197, Skip 345.
  - primitives_generated_query FRACTION=100 (1079): base all Skip; tip Fail 234, Skip 557, Crash 288 (all shim:device-lost).
  - primitive_restart + conditional_rendering.transform_feedback + provoking_vertex.transform_feedback + geometry + dgc xfb (256): base Fail 189, Skip 67; tip Fail 193, Skip 63; 4 Skip -> Fail, nothing else changed.
- pandecode clean at the tip: primitive_restart.dynamic_primitive_restart_dynamic_primitive_topology (18 compute, 1 write value, 8 suppress-prefetch), simple.basic_4_512 (16 compute).
- Nothing on the shim executes the two kernel changes (setup_xfb_buffer arithmetic, input_primitives = 0): device only.
- Default options, `caselists/baseline.txt` (19 953), tip and wt/integration-all/build with the same settings (default slots, JOBS=4): Pass 1047, Fail 7362, Skip 11422, Crash 121, Timeout 1 on both; per-case join: 0 differences. Crash classes on both: shim:query-never-available 87, shim:device-lost 18, runner:unparsed-result 10, shim:no-dmabuf-export 6, timeout 1; no DRIVER class. (run-shim.sh exits 1 and lists "worse than the base build" for both because its reference is the older panvk-v9 baseline, not feat/integration-all.)
- Run outputs (runs/xfb-fix, the smoke outputs) and ~/scratch/xfb-fix removed.
