# tess-xfb — transform feedback and primitive counting behind tessellation

Branch `feat/tess-xfb`, worktree `wt/tess-xfb`, build `build/tess-xfb`.
Base `feat/integration-2` `cc29a809e8f`. 5 commits, linear, nothing pushed.
Everything below ran on the drm-shim (it executes nothing).

## Commits

1. `f1cf2af9b6f panvk: compile what transform feedback takes from evaluation shaders`
   A TES with `xfb_info` gets the compute variant (`PANVK_TES_VARIANT_SW`) and a
   `passthrough_gs_key`, like a capturing VS. Its hardware variant skips
   `pan_nir_lower_mediump_io` then (the rasterization variant of the passthrough GS
   takes its layout and must match the formats). The key gets `VARYING_SLOT_PRIMITIVE_ID`
   (1 x uint32) when the hardware variant writes the patch ID for the FS
   (`panvk_tes_feeds_primitive_id()`, also true for an unlinked TES): the compute
   variant always writes it for a following GS, the passthrough GS copies it.
   `get_passthrough_gs()` takes a VS or a TES; (de)serialization of the key for TES;
   `panvk_tess_output_prim()` moved from `jm/panvk_vX_cmd_tess.c` to `panvk_shader.h`.
2. `4897bfaa5c7 panvk/jm: capture transform feedback behind evaluation shaders`
   `jm_xfb_bind_passthrough_gs()` picks the TES (with both tessellation stages bound)
   and the tessellator's output primitive (points / lines / triangles). The draw then
   goes through the existing TES -> GS -> XFB path of `24e8821d976`
   (`tess_stage_gs()` per generated draw). `tp->ccw` is set because `chain->gs` is,
   so the captured winding is the application's and the DCD is not flipped.
3. `84c60ab57dd panvk/jm: count the primitives of tessellated draws without a GS`
   New kernel `panlib_tess_count_prims` (libpan/tessellation.cl) and stage
   `jm_tess_stage_count_prims()` behind the tessellator: sums
   `indexCount / verts_per_prim * instanceCount` over `out_draws` and adds it to
   `prims_generated[0]` and to the clipping invocations / primitives statistics.
   Dispatched with `panvk_jm_poly_kernel_grid(chain, 1)` (slot 2 = the tessellate job)
   plus the job barrier; takes the conditional rendering predicate (in a direct chain
   the prefix sum is a Null job when the predicate fails and `out_draws` is not written).
   Chosen over binding the passthrough GS for counting: that would make every TES
   compile a compute variant and a key, and every counted draw run SW TES + GS.
   `jm_draw_has_pre_raster_effects()` already returned true for a tessellated draw
   with an active primitives generated counter, so rasterizer discard needed nothing.
   Stale comment in `jm/panvk_vX_cmd_query.c` ("no tessellation shader can be bound")
   reworded.
4. `5706e9b9ad5 panvk/jm: count the jobs that zero the count buffer behind tessellation`
   `PANVK_JM_TESS_GS_JOBS_PER_DRAW` 17 -> 18, spelled out by stage:
   2 (setup, TES) + 2 (count variant, pre-GS) + S/2 (count buffer zeroes, or the one
   prefix sum) + S/2 (scratch zeroes) + 2 (main, XFB) + 2S (query counters), S = 4.
   Assert in `jm_tess_stage_draws()` that `tess_stage_gs()` stays within it.
5. `62de8639934 docs: list shaderClipDistance for panvk on v9`

## Review round (tip `9b53b174d90` -> `62de8639934`)

The five findings were minors; all taken. Commits 2-5 were rebuilt on `f1cf2af9b6f`
(the old hashes `caf76a9ef1e`, `601c686ed21`, `eaf395703b4`, `9b53b174d90` are gone).

- Chain description in `jm/panvk_cmd_tess.h` (commit 3): the new stage is
  `[count prims]` in both lists, the helper line reads "d1 = the last compute job of
  the chain (tessellate, or the job that counts the primitives)".
- `jm_tess_stage_count_prims()` (commit 3): `panlib_1d(1)` ->
  `panvk_jm_poly_kernel_grid(chain, 1)`, the job barrier stays. The sentence "Each job
  waits for the one before it through slot 2" is true again and was left as it is.
  Tree difference to the old tip: these two files only, 10 insertions, 6 deletions.
- Messages of commits 2, 3, 4 reworded to present tense; the tree of commit 2 is
  identical to the old one.
- More coverage, see Checks: the winding_patch_list and fuzz groups, three Zink groups,
  a test program (`notes/wave2/tess-xfb-test/`) for the combinations CTS does not have.
- Device only list: three items added.

## Checks (tip `62de8639934`)

- `build.sh`: ninja exit 0, 0 warning lines. Commit 3 (`84c60ab57dd`) built alone in a
  temporary worktree (removed): exit 0, only the base's Rust warning. Commit 2 has the
  tree of the old commit 2, commit 4 is the tip without the docs line.
  v6/v7/v10-v14 libraries build.
- `test.sh`: Ok 13, Fail 0. `smoke.sh`: ALL OK (v9 traced, v7, v10). `smoke-gl.sh`: ALL OK.
- With `panvk_enable_gs_xfb=true`, each list on `build/integration-2` and on
  `build/tess-xfb`, joined per case:

  | list | cases | integration-2 | tess-xfb | differences |
  |---|---|---|---|---|
  | `dEQP-VK.transform_feedback.*tese*` | 1680 | Fail 726, Crash 954 | Fail 726, Crash 954 | 0 |
  | `transform_feedback.simple*.winding_patch_list_*` (24) + `transform_feedback.fuzz.*` (2168) | 2192 | Fail 854, Skip 1338 | Fail 854, Skip 1338 | 0 |
  | tessellation.*, clipping.*, geometry.*, transform_feedback.primitive_restart.*, conditional_rendering.transform_feedback.*, rasterization.provoking_vertex.transform_feedback.* | 1662 | Fail 910, Pass 13, Skip 739 | same | 0 |

  The 954 crashes are `shim:device-lost` on both builds, all in
  `primitives_generated_query.get.*` (the WAIT of a query that never becomes available).
  No `DRIVER:` class, no timeout. The 24 winding_patch_list cases (monolithic, fast
  GPL, optimized GPL) are Fail on both, no crash. Kept: `runs/tess-xfb-fix-tx-tese`,
  `runs/tess-xfb-fix-tx-new`; the integration-2 runs and the regression runs were
  removed after the join.
- Through Zink (`GS_XFB=1 run-shim-zink.sh`, a `-Dgallium-drivers=panfrost,zink` build of
  the tip, removed afterwards; base `build/integration-2-zink`):
  `dEQP-GLES31.functional.tessellation.*` (406),
  `dEQP-GLES31.functional.tessellation_geometry_interaction.*` (31),
  `KHR-GLES31.core.tessellation_shader.*` (140): Fail 500, Pass 69, Skip 8 on both, no
  Crash / Timeout / Missing, per-case join 0 differences. Kept: `runs/tess-xfb-fix-zink-tx`.
- Not run: the 19 953-case default-option baseline and the GL baseline (nothing the
  series changes is reachable without the option, and no file the GL driver compiles
  is touched except libpan/tessellation.cl, whose kernels only PanVK dispatches).
- Traces of CTS cases (`run-shim.sh --trace`, option on), all "pandecode-check: clean":
  - `transform_feedback.simple.depth_clip_control_tese`
    (`runs/tess-xfb-fix-trace-depth-clip-tese`): 11 compute + 1 write value,
    4 suppress-prefetch (integration-2: 1 compute, the draw is dropped).
  - `transform_feedback.simple_fast_gpl.winding_patch_list_6_ptsz`
    (`runs/tess-xfb-fix-trace-winding-fastgpl`): 10 compute + 1 write value,
    4 suppress-prefetch.
  - `primitives_generated_query.get.queue_reset.64bit.tese.xfb.rast.patch_list.pgq_default_xfb_default.two_draws.xfbq_first.before_2_queries`
    (`runs/tess-xfb-fix-trace-pgq-xfb-two-draws`): 70 compute, 6 malloc vertex,
    28 write value, 26 suppress-prefetch.
  - `primitives_generated_query.get.queue_reset.64bit.tese.no_xfb.rast.patch_list.pgq_default.single_draw.pqg_first.none`
    (`runs/tess-xfb-fix-trace-pgq-noxfb`): 9 compute (integration-2: 8).
- Traces through Zink (`GS_XFB=1 run-shim-zink.sh --trace`), both clean:
  - isolines capture, `dEQP-GLES31.functional.tessellation.invariance.primitive_set.isolines_equal_spacing_ccw`
    (`runs/tess-xfb-fix-zink-trace-isolines_equal_spacing_ccw`): 16 compute,
    1 malloc vertex, 6 write value, 5 suppress-prefetch.
  - point mode capture, `...primitive_set.triangles_equal_spacing_ccw_point_mode`
    (`runs/tess-xfb-fix-zink-trace-triangles_equal_spacing_ccw_point_mode`): 15 compute,
    1 malloc vertex, 6 write value, 4 suppress-prefetch.
- Test program `notes/wave2/tess-xfb-test/pvk-tess-xfb.c` (`./build.sh`, then
  `./run.sh <builddir> <outdir> <arguments>`; sources only are kept): one tessellated
  draw of two patches, VS + TCS + TES + an FS that reads gl_PrimitiveID; the TES
  captures a vec4 and gl_PrimitiveID with `xfb`. The predicate of `cond` fails (0).
  All runs exit 0 and are "pandecode-check: clean". Compute / malloc vertex /
  write value / suppress-prefetch, traces in `runs/tess-xfb-fix-prog-tess-xfb-<arguments>`:

  | arguments | integration-2 | tess-xfb |
  |---|---|---|
  | `tri xfb` | 9 / 1 / 1 / 1 | 14 / 1 / 1 / 5 |
  | `iso xfb` | 9 / 1 / 1 / 1 | 14 / 1 / 1 / 5 |
  | `pt xfb` | 9 / 1 / 1 / 1 | 13 / 1 / 1 / 4 |
  | `tri xfb indirect` | 12 / 2 / 1 / 7 | 22 / 2 / 1 / 15 |
  | `tri xfb indirect indexed` | - | 22 / 2 / 1 / 15 |
  | `tri cond query` | 9 / 1 / 4 / 7 | 10 / 1 / 4 / 7 |
  | `tri cond query indirect` | 11 / 2 / 4 / 7 | 12 / 2 / 4 / 7 |
  | `iso cond query` | - | 10 / 1 / 4 / 7 |
  | `pt xfb indirect cond query` | 12 / 2 / 4 / 7 | 20 / 2 / 4 / 13 |

  Job headers read from the dumps:
  - `tri cond query` (direct chain under a predicate): 4 = predicate patcher (SP),
    5-9 = SW VS, TCS, count, prefix sum, tessellate (d1 = 4, d2 = the job before, SP),
    10 = the counting kernel (Barrier, d2 = 9), 11 = draw helper (SP, d1 = 10),
    12 = MALLOC_VERTEX (d1 = 11).
  - `tri cond query indirect`: 5 = tessellation setup (SP), 6-10 = the five patched
    jobs (d1 = 5), 11 = the counting kernel (Barrier, d2 = 10), 12 / 14 = the helpers
    of the two generated draws (SP, d1 = 11), 13 / 15 = MALLOC_VERTEX.
  - `tri xfb indirect` (two patchers in one chain): 4 = tessellation setup (SP),
    5-9 = its five jobs (d1 = 4), then for each of the two generated draws GS setup
    (SP, d2 = the job before: 9, then 14), SW TES, pre-GS (Barrier), GS main and XFB
    (d1 = that GS setup), helper (SP), MALLOC_VERTEX; the second MALLOC_VERTEX waits
    for the first through d2.

## Not done

- Pipeline statistics: `pipelineStatisticsQuery` is not advertised, so nothing of it
  can run. The counting kernel adds the clipping statistics of a tessellated draw;
  tessellation control patches and evaluation shader invocations are not counted.
- A transform feedback query (primitives written / needed) of a TES-last draw whose
  TES captures nothing while transform feedback is active counts nothing, as for a
  VS-last draw (no GS is bound).
- shaderCullDistance, fillModeNonSolid, geometryStreams: untouched.
- `pvk-tess-xfb` only fails predicates (value 0) and reads nothing back; on the shim
  the job chain is the same for a passing predicate.
- No CTS case of these runs combines tessellation + geometry shader + dynamic counts +
  shared query counters, so the per-draw job bound assert is not exercised at its limit.

## Device only

- TES-last transform feedback: captured data and vertex order (winding through
  `poly_tess_params::ccw`), for triangles, isolines and point mode (with and without
  gl_PointSize), the offsets across several generated draws.
- winding_patch_list: exactly 9 captured vertices per patch (inner level 2, outer
  level 1), with gl_PrimitiveID captured from the compute variant of the TES, for the
  monolithic, fast GPL and optimized GPL pipelines.
- An indirect tessellated draw with TES-last capture: the tessellation setup kernel and
  the GS setup kernel of each generated draw both patch jobs of one chain
  (`pvk-tess-xfb tri xfb indirect`, also `indexed`).
- The patch ID a fragment shader reads while a passthrough GS is bound behind a TES
  (PRIMITIVE_ID copied from the compute variant of the TES), linked and unlinked
  (fast GPL / shader object) pipelines.
- Rasterized output of a TES-last draw while capturing: the rasterization variant of
  the passthrough GS on the varying layout of the hardware TES (non-mediump formats).
- Primitives generated of a tessellated draw without a GS: the value, for each
  domain / points mode, instanced, indirect, and for a draw the setup kernel drops
  (heap full: empty draws, count 0).
- The counting kernel under conditional rendering, direct chain: the tessellation jobs
  sit in a predicate table and `out_draws` stays unwritten when the predicate fails;
  the report must not move (`pvk-tess-xfb tri cond query`, and with `indirect`), and
  must move by the right amount when it passes.
- Primitives generated with a passthrough GS behind a TES (pre-GS kernel per
  generated draw), together with a transform feedback query on the same stream.
- 64-bit report add of `panlib_tess_count_prims` next to the 32-bit adds of the
  pre-GS kernel on the same report.
- Clipping invocations / primitives added by the counting kernel, once
  pipelineStatisticsQuery can be exposed.

## Shim baselines refreshed (2026-12-05)

The stored references of `run-shim.sh` and `run-shim-gl.sh` are now runs of
`wt/integration-2/build` (feat/integration-2 `cc29a809e8f`, default options). The build
directory was only read. No Mesa commit: the harness is not in a repository.

- Old references kept: `baseline.old-f68fa3c/` (panvk-v9 `f68fa3c`, with its
  `baseline.txt` inside) and `baseline-gl.old-b60cc8e/` (feat/queries `b60cc8e`, with
  its `baseline-gl.txt` inside).
- Vulkan, `caselists/baseline.txt` (19 953), three runs: Pass 1058, Fail 7994,
  Skip 10785, Crash 115, Timeout 1 each time, per-case join 0 differences
  (662 s, 652 s, 718 s). Crash classes: shim:query-never-available 80,
  shim:device-lost 19, shim:no-dmabuf-export 6, runner:unparsed-result 10, timeout 1;
  no `DRIVER:`. The second and third run were compared by the script with the new
  `baseline/results.csv` already in place: exit 0, worse 0, other changes 0, new crashes 0.
- GL, `caselists/gl-baseline.txt` (19 552, 18 147 run): three runs Pass 7533, Fail 6783,
  Skip 3790, Warn 41, no Flake/Crash/Timeout/Missing, join 0 differences (62-63 s).
  Against the new `baseline-gl/`: exit 0, worse 0, other changes 0, 0 extension or
  limit changes.
- Identical reruns show no unstable case at all (deqp-runner's shuffle has a fixed
  seed, so every case sits behind the same cases). The order-dependent ones only
  show when the cut into processes changes, which is what a branch that exposes
  cases does. So both lists also ran in two other orders on the same build
  (`tac <list>`, `shuf --random-source=<(yes) <list>`):
  - Vulkan reversed: Pass 1075, Fail 7958, Skip 10785, Crash 134, Timeout 1; 139 status
    changes. Shuffled: Pass 1072, Fail 7978, Flake 2, Skip 10785, Crash 115, Timeout 1;
    124 changes. Union 190 cases (73 in both) = `baseline/unstable.txt`
    (Fail -> Pass 92, Pass -> Fail 62, Fail -> Crash 57, Crash -> Fail 37, Crash -> Pass 7,
    Pass -> Crash 6, Fail -> Flake 2; no `DRIVER:` class in either run).
  - GL reversed: Pass 7531, Fail 6787, Skip 3790, Warn 39; 148 changes. Shuffled:
    Pass 7511, Fail 6801, Skip 3790, Warn 45; 134 changes. Union 209 cases; with the
    17 of the old `unstable.txt` (3 in both) `baseline-gl/unstable.txt` has 223.
  - Of the 46 cases the first Vulkan run had as "worse" against the old baseline, 34
    are in the new unstable list; of the 21 of GL, 8 (the other 13 are real result
    changes between feat/queries and the integrated build, now part of the reference).
- `run-shim.sh` had no unstable list. It now reads `baseline/unstable.txt` the way
  `run-shim-gl.sh` reads its own: those cases are left out of "worse than the base
  build" and of the new crashes, except when `crash-reasons.sh` classes their crash as
  `DRIVER:` (`driver-crashes.txt`, `unstable-ignored.txt` in the run folder). The
  script was replaced by rename, no run of it was active.
- `baseline.txt`, `baseline-gl.txt` rewritten for the new numbers; README: file list,
  run-shim.sh description (116 own crashes, unstable list, the reference build is
  `build/integration-2`), "Baseline of the reference build" with the refresh
  procedure, GL baseline paragraph and table.
- Limits: two extra orders are a sample, not a proof; a case outside the unstable
  lists can still flip when a branch changes the cut. `build/base` still exists and
  the README history sections of the first wave still talk about it.
- Last check with everything in place (`baseline/run.log`, `baseline-gl/run.log`):
  `run-shim.sh wt/integration-2/build caselists/baseline.txt` exit 0, worse 0 (190
  ignored), other changes 0, new crashes 0; `run-shim-gl.sh` on the GL list exit 0,
  worse 0 (223 ignored), 0 extension or limit changes. The reversed Vulkan list with
  the new script: exit 0, worse 0, new crashes 0 (it was exit 1 with 70 worse and 41
  new crashes without the unstable list).
- Run folders `runs/baseline-i2-*` and `~/scratch/baseline-refresh` removed.
