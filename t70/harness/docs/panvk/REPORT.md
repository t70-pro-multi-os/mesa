# PanVK on Valhall JM (v9) for the T70 Pro — first series

Date: 2026-12-01. Target: Teclast T70 Pro, MediaTek MT6789, Mali-G57 MC2
(GPU_ID 0x9093, Valhall v9, Job Manager frontend), upstream `panfrost`
kernel driver, Mesa `pan_kmod` panfrost backend. **Nothing was run on the
device**; all testing is hardware-free (panfrost drm-shim).

## TL;DR

- A commit series on top of upstream Mesa main (`2e12ccf`, 27.0.0-devel)
  turns PanVK on for v9 through the existing JM backend plus the Valhall
  descriptor model already used by the CSF backend. It is gated behind
  `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1` like v6/v7/v11/v14, and advertises
  Vulkan 1.3 like v6/v7 (non-conformant).
- Native arm64 build on the builder (gallium panfrost + PanVK + Kraid) is
  clean, every commit builds, the 12 panfrost unit tests pass.
- On the panfrost drm-shim posing as a Mali-G57, `vulkaninfo` works and an
  offscreen test that records every kind of command a game/Zink frame uses
  submits without crashing; `PANVK_DEBUG=trace` (pandecode) decodes the
  generated v9 job chains (MALLOC_VERTEX, compute, fragment, write-value,
  helper jobs, Valhall FBD/DCD/resource tables) without decode errors.
  dEQP results: section 4.
- The work is a port, not a copy of the forks: kbase code is not needed at
  all with the panfrost kernel driver, and the v9 draw path follows the
  gallium v9 job layout and the CSF descriptor code.


## 1. What the forks and the upstream draft do

| Source | Base | How v9 is done | kbase / platform-only parts (not needed with panfrost) | v9 parts that matter |
|---|---|---|---|---|
| Lock283/panvk-g99-jm (patch series + notes; MT6789, kbase r54p1 — our exact chip) | Mesa 26.3-devel `6598829` | v9 code appended under `#else` of a `PAN_ARCH < 9` block in `jm/panvk_vX_cmd_draw.c`; MALLOC_VERTEX draws; compute PAYLOAD; lots of env-var A/B switches and debug prints | 0003/0005/0012 (kbase atom submit), 0013 (EXEC_VA ordering), 0041 (fences on a kbase fd), 0052–0056 (Android HAL, MTK gralloc fd[1], sync_fd, VkEvent on kbase), 0015/9001 (Termux) | HW-validated fixes I folded in from the start: FAU count on every shader env (0010/0031/0040), zeroed MALLOC_VERTEX job (0043), v9 precomp (0032), indirect helper writing sysvals and instance-rate offsets (0033/0038/0039), base vertex/first index (0034), early-ZS/no-FS DCD + batch-split stale pointer (0058), per-sample/A2C/depth source/clamp (0059), per-layer draws (0048), tiler-context provoking vertex (0012). Experimental: MDI, robustness2, sampler min/max + cubic emulation, rejecting GS/tess pipelines |
| xodiosx / apexspan-svg mesa-panvk-mali-g57 (MT6835, G57 MC2, kbase, Termux:X11) | Mesa 26.x | Same lineage as above | kbase batch merging + async submit, X11 userbuf/MIT-SHM WSI | `nullDescriptor`/robustness2 exposed on v9 so Zink loads (glmark2/Zink 132 at 640x480, vkmark 248); MSAA resolve-on-store fix; reports a fragment-stage hang with multi-layer instanced vk_meta blits in *its* layered approach (worked around by per-layer blits) |
| JimVulkan/mali-panvk (local copy `teclast-t70pro/mesa`, read only) | Mesa 27.0-devel | Separate `jm/panvk_v9_cmd_draw.c` (2.5k lines) with GS/tess/XFB emulation via worst-case output slots, BC texture emulation | `lib/kmod/kbase_kmod.c` + kbase JM ABI, Android gralloc | Separate-file structure (same choice as here). GS/tess approach is not upstream's `src/poly` |
| Upstream draft !40244 (Collabora, Ashley Smith; last update 2026-04-23) | Mesa main 2026-03 | In-place `#if PAN_ARCH == 9` in `jm/panvk_vX_cmd_draw.c`, debug `printf`s left, "passes dEQP compute*, some rasterization*" | — | Confirms MALLOC_VERTEX + Valhall DCD + tiler-context provoking vertex. Its precomp payload swaps workgroup size/count (bug). Its HACK commit re-opens the DRM node per VkDevice because panfrost ties the GPU VM to the file descriptor (see gaps) |

Everything kbase-specific (submission, syncs, memory flags, EXEC_VA,
gralloc handle layout) is irrelevant here: the panfrost kernel driver plus
`pan_kmod` panfrost, `DRM_IOCTL_PANFROST_SUBMIT` and DRM syncobjs already
drive v9 for the gallium driver (Mesa CI runs G57 on MT8192).

Coordinator notes I used: Suppress-Prefetch on the patching helper (set),
the missing v9 libpan draw helper and JM v9 precomp (both added), GS/tess
through upstream `src/poly` later (geometry shaders are hidden on v9 for
now), conditional rendering (still not exposed on JM; rewriting the
following jobs to NULL jobs is the plan when it is), staying close to
!40244 (same job/descriptor choices, but a separate draw file; easy to fold
into whatever layout upstream wants).

## 2. Design

- **Separate draw file.** Bifrost and Valhall share the job manager, not
  the draw descriptors, so `jm/panvk_vX_cmd_draw.c` stays Bifrost-only and
  `jm/panvk_vX_cmd_draw_valhall.c` holds the v9 draw path. Compute,
  precompiled kernels, batches, queries, events and the queue stay shared
  with `#if PAN_ARCH >= 9` blocks.
- **A draw is one MALLOC_VERTEX job** (as in gallium v9): Primitive,
  instance count, varying allocation strides, tiler-context pointer,
  scissor (viewport ∩ scissor as on CSF), primitive size, indices, Valhall
  DCD, and position + varying shader environments. Direct indexed draws
  need no helper job (Bifrost needs a GPU min/max index search).
- **Descriptors follow CSF**: VS driver set (attributes, dummy sampler,
  dynamic buffers, vertex buffers incl. NULL_DESCRIPTOR), FS driver set
  (varying attributes, dummy sampler, dynamic buffers), resource tables via
  the shared `cmd_prepare_shader_res_table`, blend descriptors (blend
  shaders included) and ZSD as on CSF minus v10+ fields, DCD flags 0/1 as
  CSF's `build_dcd_flags` (early-ZS LUT, FPK, per-sample, A2C, coverage).
  The FAU count is set on every shader environment.
- **Base instance** is folded in per-instance attribute offsets, the job
  instance offset stays 0 (as CSF does; needed for divisors).
- **Indirect draws** (one draw per call): new libpan v9 kernels patch the
  job (counts, base vertex, index address; NULL job when empty), the VS
  sysvals (gl_BaseVertex/BaseInstance) and the per-instance attribute
  offsets. The draw depends on the helper through dependency slot 1:
  `pan_jc_add_job()` overwrites slot 2 with the tiler chain for tiler jobs,
  which silently drops the helper dependency on the Bifrost path (an
  upstream bug the Lock283 notes observed indirectly).
- **Layers / multiview** use the JM model: one single-layer tiler context
  and one FBD per layer, draws replayed per layer/view with the `layer_id`
  sysval, gl_Layer writes lowered to a primitive filter (the Bifrost pass,
  now also on v9), fragment shaders read the layer from the FBD frame
  argument. Without multiview a draw only goes to layer 0 unless the VS
  writes gl_Layer (spec behaviour, and cheaper than Bifrost which replays
  every draw on every layer).
- **Compute**: single PAYLOAD section, the CSF task-split heuristic
  (moved to a shared header), indirect dispatch through the existing
  `panlib_indirect_dispatch` v9 path; precompiled kernels likewise.
- **Shader side**: unchanged Valhall compiler path (Kraid by default,
  `PAN_USE_KRAID=` to switch); v9 only gains the JM layer handling and the
  merged-workgroup non-uniform marking that v10 already had.
- **drm-shim**: syncobj export now returns a dummy fd so Vulkan fences and
  semaphores work through the shim (needed to submit anything with a fence).

## 3. Commits

On upstream main `2e12ccf`; author lexia lim; each
body explains why; last line `Co-Authored-By: Claude Opus 5.5`. Every
commit builds (checked one by one); v9 is only compiled from commit 10.

| # | Commit | What and why |
|---|---|---|
| 1 | `5ea42a3` drm-shim: hand out a file descriptor for syncobj exports | Vulkan fences/semaphores export the queue syncobj to a sync file; the stub left fd = -1 and PanVK JM asserted on the first fenced submit. Test infrastructure only |
| 2 | `61e6d0b` panvk: move the compute task split heuristic to panvk_cmd_dispatch.h | v9 compute payload has the same task increment/axis as CSF; no functional change |
| 3 | `0646ad5` panvk: keep the JM render state around on v9 | Attachment BO list and load/store tracking were `PAN_ARCH < 9` because JM used to mean Bifrost; vertex-input base-instance state now also on v9 |
| 4 | `f34edc8` panvk: render layers and views one draw at a time on v9 | v9 has no hardware multiview; JM already keeps one tiler context/FBD per layer, so reuse Bifrost's layer_id sysval + gl_Layer primitive filter in the VS; FS keeps the frame argument |
| 5 | `72e415a` panvk: mark accesses non-uniform with merged workgroups on v9 | Workgroup merging was already enabled on v9 but the non-uniform marking that makes it safe was v10+ only (latent correctness bug for v9) |
| 6 | `b535ffa` panvk/jm: prepare batches for Valhall framebuffer descriptors | Frame-shader DCDs need a TSD (batch-owned on JM), no DCD flags 2 before v10, one DCD set for all layers, provoking vertex in the tiler context, per-layer tiler context layer offset |
| 7 | `b234d7a` pan/libpan: add indirect draw helpers for v9 | GPU-side patching of MALLOC_VERTEX jobs, VS sysvals and per-instance attribute offsets |
| 8 | `fb4b0a8` panvk/jm: add Valhall compute jobs | PAYLOAD-based compute jobs for dispatch and precompiled kernels, driver set + resource table like CSF |
| 9 | `f94d111` panvk/jm: add a Valhall draw path | `jm/panvk_vX_cmd_draw_valhall.c` (MALLOC_VERTEX draws, descriptors, indirect, layers); meson splits Bifrost/Valhall JM draw files |
| 10 | `718a511` panvk: enable v9 (Mali-G57, G68, G77, G78) behind the broken driver flag | meson arch lists, arch dispatch, `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER` gating, geometry shaders hidden on v9, docs table |
| 11 | `f68fa3c` panvk: expose nullDescriptor on v9 | Zink hard-requires it; the Valhall pieces were already there, plus zeroed 8-bit indices for maintenance6 null index buffers (v9 has no index-buffer size) |

Size: 18 files, +1937/−93 (the new draw file is 1485 lines).

Patch files: `patches/` next to this report (`git format-patch`). Branch
`panvk-v9-jm` in `/home/builder/panvk/mesa` on the builder.

## 4. Build and test results

All on the builder VM (Ubuntu 26.04 arm64, 14 vCPU, shared with other
workers' builds), Mesa configured by `scripts/configure.sh`
(debugoptimized with asserts, `-Dvulkan-drivers=panfrost
-Dgallium-drivers=panfrost[,zink] -Dtools=drm-shim,panfrost
-Dbuild-tests=true`, Kraid on). Logs are in `logs/`.

| Test | Result |
|---|---|
| Build of every commit (bisectability) | 11/11 OK (`logs/series-build*.log`); no new warnings |
| `meson test --suite panfrost` (genxml/pack, tiling, blend, clear, attribute, CS builder, Bifrost/Valhall compiler tests, Valhall asm/disasm, Kraid, PanVK symbols) | 12/12 OK (`logs/meson-test-panfrost-final.log`) |
| `vulkaninfo` on drm-shim, `PAN_GPU_ID=9093` | Mali-G57 enumerates, Vulkan 1.3 API, full output without errors (`logs/vulkaninfo-g57-shim.txt`); features: multiview, shaderDrawParameters, 16-bit storage, variable pointers, YCbCr, descriptor indexing/buffers, BDA, sync2, dynamic rendering, timeline semaphores, nullDescriptor; no GS/tess/MDI/timestamps |
| `smoke/pvk-smoke` (offscreen: texture upload, fill, compute direct/indirect/secondary, direct/indexed (restart)/indirect/indexed-indirect/instanced/firstInstance/negative vertexOffset draws, points, lines, precise occlusion queries + copy, 4x MSAA with sample shading + A2C + resolve, 2-view multiview, layered clear, blit, clear, readback, two submits for batch re-issue) | OK on v9 (G57), and still OK on v7 (G52) and v10 (G610) shims; OK with Kraid and with the C Valhall compiler (`logs/smoke-final.log`) |
| Same with `PANVK_DEBUG=trace` (pandecode of every job chain) | Decodes cleanly (`logs/pandecode-smoke*`): MALLOC_VERTEX jobs with per-layer tiler contexts, FBD frame argument/internal layer index per layer, helper (Suppress Prefetch) → draw with dependency 1 = helper, Valhall frame-shader DCDs, compute PAYLOAD jobs, Valhall ISA of precompiled kernels. Only "XXX" lines are the deliberately invalid attribute descriptors of unused VS attribute slots (same trick as CSF) |
| Zink on PanVK v9 on the shim (`smoke/egl-info`, surfaceless EGL) | `zink Vulkan 1.3(Mali-G57 MC4 (MESA_PANVK))`, OpenGL ES 2.0 / OpenGL 2.1 — same level as G610 on the same shim (`logs/zink-shim.log`). Zink hard-requires `nullDescriptor` (`zink_screen.c`), which commit 11 provides |
| dEQP-VK 1.4.7.1 subsets on the shim, 16 335 cases (info, api.info/device_init/smoke/version_check/object_management/buffer/command_buffers, draw.renderpass simple/indexed/indirect/instanced, compute.pipeline.basic, multiview.masks, query_pool.occlusion_query, memory.allocation.basic, glsl.builtin.function.common), deqp-runner, 8 jobs | v9: **11598 Pass, 1635 Fail, 3031 Skip, 71 Crash**; v7 baseline on the same shim/build: 11602 Pass, 1609 Fail, 3050 Skip, 74 Crash. Every crash on both is a shim artifact: 69/72 occlusion `wait_query` cases get `VK_ERROR_DEVICE_LOST` because nothing ever writes query availability, 2 are the shim's fake memory heap running out (`util_vma_heap_free` assert). **No v9-specific crash.** Fails are expected (nothing executes, readbacks are zero). v9 vs v7 differences: robustness2/maintenance6 null-descriptor tests now run instead of skip, plus occlusion-query noise (`logs/deqp-shim-v7-vs-v9.txt`, per-group table `logs/deqp-shim-v9-groups.txt`) |

What the shim cannot tell: whether any pixel or compute result is right.
Pass counts above are API/query tests; rendering/compute correctness needs
the device.

## 5. Status

**Implemented on v9:** vkCmdDraw/DrawIndexed/DrawIndirect/
DrawIndexedIndirect (drawCount ≤ 1), instancing incl. divisors and
firstInstance, primitive restart, points with shader point size, lines
(width, Bresenham), depth/stencil, depth bias/clamp/clip, blending
including blend shaders and dual-source, logic ops (via blend shaders),
MSAA, sample shading, alpha-to-coverage, precise occlusion queries,
multiview (replay), layered rendering through vk_meta, render-pass
preload/resolve frame shaders, secondary command buffers (vk_cmd_enqueue
as on Bifrost), compute direct/indirect with workgroup merging, precompiled
kernels (fill, copies, query copies), events, descriptor indexing and
descriptor buffers (shared Valhall code), nullDescriptor (for Zink).

**Hidden / not implemented on v9:** geometry shaders, tessellation,
transform feedback, multiDrawIndirect and drawIndirectCount, timestamp
queries, conditional rendering, shaderOutputLayer/Viewport, sampler
min/max reduction, robustBufferAccess2/robustImageAccess2, maintenance6
null index buffers in *indirect* indexed draws (dropped; only wrong for
point lists — direct draws get zeroed indices).

**Most likely to need fixes on silicon** (no hardware run yet):
1. Varying allocation (`vertex_packet_stride = generic_size + 16`) and
   FIFO point size — copied from gallium v9, unverified with PanVK's
   varying layout.
2. Per-layer tiler contexts with the CPU-side `layer_offset` making the FBD
   select primitive list 0 — consistent in pandecode, unverified on HW.
3. Indirect helper ordering (dep slot 1 + Suppress Prefetch on the helper).
4. Batch re-issue (simultaneous use): headers are reset and the helper
   rewrites the job type each time; not exercised on HW.
5. Blend/ZSD descriptors are rebuilt per draw (correct, CPU cost).

## 6. Gaps

### 6.1 To Vulkan 1.1 conformance on the T70

| Gap | Why it matters | Notes |
|---|---|---|
| First hardware run | Nothing above has executed on silicon | vkcube/vkmark headless, then dEQP subsets with `PANVK_DEBUG=sync,trace` to catch faults |
| Full dEQP-VK mustpass triage on HW | Conformance = whole mustpass, CTS version Mesa CI pins (1.4.7.1) | Start from v7's skip/fail lists; JM batches are serialized per submit, so expect timeouts on heavy tests |
| One GPU VM per DRM fd on panfrost | CTS creates many VkDevices; all share one 4 GiB VA space through the dup'ed fd (the 128 MiB tiler heap is per device) | !40244 has a HACK re-opening the node per device; needs a clean `pan_kmod` API. Affects v6/v7 too |
| Index buffer robustness | `robustBufferAccess` covers index fetch; v9 has no index-buffer-size field (v10 CSF does) | Clamp indexCount on CPU for direct draws, in the helper for indirect |
| Kernel: panfrost uAPI 1.2 in the T70 6.12 tree | PanVK runs on ≥ 1.1, but 1.6 (`SYNC_BO`, `WB_MMAP`, `SELECTED_COHERENCY`) is what gives cached host-visible memory (fast readback, staging), 1.3 gives the timestamp query | Backport list for the kernel worker: SYNC_BO/QUERY_BO_INFO (1.6), timestamps (1.3); JM contexts (1.5) only matter for priorities |
| Timestamps | Not required by 1.1, but used by many apps for frame pacing | Needs uAPI 1.3 and a v9 WRITE_VALUE system-timestamp job (gallium already does this) |
| Conformance submission | Khronos process | Only after a clean mustpass on the T70 |

Vulkan 1.1 core features (multiview, shaderDrawParameters, 16-bit storage,
variable pointers, YCbCr, device groups, external memory/sync queries,
subgroups) come from shared PanVK/Valhall code; multiview is implemented
here by replay.

### 6.2 What Android games (Waydroid) need

Most mobile engines only need the Android Baseline profile: Vulkan 1.1,
ETC2/ASTC, MSAA, compute/SSBO, instancing, `drawIndirectFirstInstance`,
`fullDrawIndexUint32`, `samplerAnisotropy`, `independentBlend` — all
exposed. Gaps: performance (see effort), timestamps, pipeline-cache/
shader-cache warmup, and the Android path itself (gralloc/AHB import via
Waydroid, `-Dplatforms=android` or a host-side Vulkan for Waydroid). ANGLE-
on-Vulkan (if ever used instead of native panfrost GLES) needs transform
feedback or `vertexPipelineStoresAndAtomics`.

### 6.3 What Zink needs

- Hard requirement `nullDescriptor` (robustness2): **exposed on v9 by
  commit 11** — Zink now gets past device selection.
- GL 3.0+ needs transform feedback, GL 3.2 needs geometry shaders, 4.x needs
  tessellation, multi-draw-indirect/indirect count, robustBufferAccess2,
  etc. Without XFB/GS, Zink on v9 stays at a low desktop GL / GLES level,
  while native gallium panfrost already gives GLES 3.1 / GL 3.1 on G57, so
  Zink is only interesting once GS/XFB/tess exist.

### 6.4 What DXVK needs (D3D9/10/11)

DXVK 2.x's device checks expect (among others): geometryShader, tessellationShader (FL11),
transform feedback (EXT_transform_feedback), robustBufferAccess2 +
nullDescriptor (EXT_robustness2), multiDrawIndirect, depthClipEnable,
customBorderColor, shaderClip/CullDistance, fillModeNonSolid,
vertexPipelineStoresAndAtomics (UAVs in VS), and BCn textures. On v9 that
means: GS/tess/XFB through upstream `src/poly` on the JM path (compute
jobs + GPU-generated draws, which needs indirect draw with GPU-written
counts — the v9 helper is the starting point), MDI (CPU-unrolled jobs +
draw_id sysval), RBA2, BC4–BC7 (and possibly BC1–3) decompression on upload
(the xodiosx notes say BC1–3 decode natively on a G57, BC4–7 do not),
vertex-stage stores (hazardous with IDVS re-execution before v13),
shaderClipDistance/CullDistance (not exposed on any Mali yet, needs VS
lowering + discard), and fillModeNonSolid emulation.

## 7. Effort estimate (one experienced developer with the device)

| Step | Estimate |
|---|---|
| HW bring-up: first triangle, vkcube, fix descriptor/job mistakes found by pandecode + faults | 1–2 weeks |
| dEQP-VK subsets to v7-like pass rates (draw, pipeline, compute, api, renderpass, multiview, query) | 3–6 weeks |
| Clean mustpass for Vulkan 1.1-level conformance on the T70 | 2–3 months total |
| Performance pass: cache blend/ZSD/DCD between draws, hardware layered tiling instead of replay, MDI by CPU unrolling, AFBC everywhere, cached memory (kernel 1.6), compute task split tuning, JM batch merging of compute work, Kraid vs C compiler comparison | 1–2 months, ongoing |
| GS/XFB/tess via `src/poly` on v9 JM | 1–2 months |
| DXVK-ready feature set (above + RBA2 + BCn emulation + misc) | 3–5 months |

## 8. Reproducing

- Mesa: `git clone https://gitlab.freedesktop.org/mesa/mesa.git`,
  `git checkout 2e12ccf`, `git am patches/*.patch`.
- Builder host deps (Ubuntu 26.04 arm64, installed with apt): meson 1.10,
  LLVM/clang 21, libclc-21, LLVMSPIRVLib 21, glslang, spirv-tools,
  python3-mako/yaml, libdrm, gtest, and newly `rustc bindgen` (Kraid, the
  default Valhall compiler) and `vulkan-tools`. `deqp-runner` was installed
  with `cargo install` into `~/.cargo/bin`.
- `scripts/configure.sh` (debugoptimized, asserts on, panfrost GL+VK,
  drm-shim and panfrost tools, tests), then `ninja -C ~/panvk/build`.
- `source scripts/shim-env.sh` (panfrost drm-shim as G57,
  `PAN_GPU_ID=9093`), then `vulkaninfo`, `smoke/pvk-smoke smoke/`, or
  deqp-vk. `PANVK_DEBUG=trace` writes pandecode dumps of every job chain.
- `scripts/build-cts.sh` builds deqp-vk 1.4.7.1 into `~/panvk/build-cts`;
  `scripts/run-deqp-shim.sh <gpu_id> <out>` runs the subset list
  (`logs/deqp-shim-caselist.txt`) on the shim with deqp-runner.
- `scripts/make-commits.sh` / `check-series.sh` split and build-check the
  series (the patches in `patches/` are authoritative: commit 11 was later
  amended directly).

## 9. Notes for the kernel side (read-only look at the T70 kernel tree)

The T70 6.12 panfrost driver reports uAPI **1.2**. PanVK/pan_kmod work on
≥ 1.1, so nothing blocks bring-up. Worth backporting later, in order:
1.6 (`SYNC_BO`, `QUERY_BO_INFO`, `SELECTED_COHERENCY`, WB mmap → cached
host-visible memory types, the biggest CPU-side win), 1.3 (system
timestamp + frequency → timestamp queries, GL timer queries), 1.5 (JM
context priorities; not used by PanVK JM today), 1.4 (BO labels, debug
only). Panfrost keeps one GPU VM per open file; PanVK dup()s the fd per
VkDevice, so all devices share 4 GiB of VA (see gaps).

## 10. Disk use on the builder

`/home/builder/panvk`: Mesa clone 347 MB, Mesa build 3.0 GB, VK-GL-CTS
source 2.1 GB + deqp-vk build 1.6 GB, Lock283 notes clone 41 MB. The
builder root was at 95 % (24 GB free) at the end, mostly from other
builds; the CTS source and build (3.7 GB) can be deleted if space is
needed and rebuilt with `scripts/build-cts.sh`. The upstream draft MR clone
and all dEQP/pandecode run outputs were removed (results are in `logs/`).
