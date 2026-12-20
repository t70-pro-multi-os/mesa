# perf-parity / gl — where Mesa's panfrost GLES is expected to be slower than the blob on Mali-G57 (v9)

2026-12-02. Read-only study: nothing was built, run or measured. The device was not touched.
Every effect size below is an expectation, not a measurement. There is no blob baseline yet.

Marks: **[source]** = read in code at the quoted file:line, **[doc]** = taken from an earlier document or log, **[guess]** = my inference.

Trees read
- Mesa tree `T` = builder `~/src/wt/mesa-feat/wt/jm-query-core` (branch `feat/queries`, head `278f599bfd4`, `VERSION` = `27.0.0-devel`, upstream base `2e12ccfcc04` of 2026-12-01). Paths below without a prefix are in `T`.
- Upstream tag `mesa-26.0.8` = what the image ships for GL. Read by streaming single files from gitlab.freedesktop.org (nothing saved). Quoted as `26.0.8:<file>:<line>`.
- Kernel = builder `~/ubuntu-touch-t70pro/kleaf/kernel-6.12` (`K:`), vendor modules = `~/ubuntu-touch-t70pro/kleaf/kernel_device_modules-6.12` (`V:`).
- Logs: `scratchpad/dmesg-rc8r.txt`, `scratchpad/k-round1/k-boot/*`, `scratchpad/blob/notes/*.md`, `scratchpad/blob/PARITY-TICKETS.md`, `scratchpad/k-ui-audit/RAW.json`.

---

## 0. Which Mesa draws GL in the image, and what differs from the tree

- The rootfs manifest (`builder:~/out/rootfs/ubuntu-touch-android9plus-rootfs-arm64.tar.gz.manifest`) lists `libgl1-mesa-dri`, `mesa-libgallium`, `libegl-mesa0`, `libgbm1`, `libglx-mesa0` all at **mesa 26.0.8-1ubuntu0.3**, and `mesa-vulkan-panvk-v9 27.0.0~devel+git20261201.f68fa3c5aefd+p1` [doc]. So **GL = distro Mesa 26.0.8; only PanVK comes from our tree** (`host/build-debs.sh:29-35,253-254` in the port repo [source]).
- Lomiri itself is Qt 5.15 on GLES (`libqt5gui5-gles 5.15.18`, `libqt5quick5-gles`), qtmir `0.7.2…t70pro11`, Mir `2.28.0…t70pro9` (same manifest [doc]).
- Kernel panfrost reports driver version **1.2** (`K:drivers/gpu/drm/panfrost/panfrost_drv.c:599-600` [source]; `dmesg-rc8r.txt:4850` "Initialized panfrost 1.2.0" [doc]). The 1.3–1.6 backport exists only as a branch (PARITY-TICKETS KP-01 [doc]).

Differences 26.0.8 → tree that matter for GL speed (each checked in both):

| Area | 26.0.8 (shipped) | tree (27.0-devel) |
|---|---|---|
| CRC validity | valid only after a frame that covers the whole target **and** clears it: `26.0.8:src/panfrost/lib/pan_desc.c:1113-1136` (`new_valid = *valid \| (full && clean_tile_write)`), selection skips an invalid RT on a partial frame (`:91-96`) [source] | CRC buffer is zeroed from the CPU and is valid from the first frame, partial or not: `src/panfrost/lib/pan_desc.c:1162-1181,1289-1299` [source] |
| Empty-tile elimination | absent (no `empty_tile_*` in `26.0.8:pan_desc.c`) [source] | on, single RT: `pan_desc.c:1304-1314,1570-1571` [source] |
| Shader compiler for v9 | C backend (`bi_*`/`va_*`) only | **Kraid** (Rust) is the default for arch ≥ 9 when Mesa is built with `panfrost-rust` (default true): `src/panfrost/compiler/pan_compiler.c:55-80`, `meson.options:934-938`. First Kraid commit is `d88b53075a5` of 2026-04-08, v9 IDVS varyings `e67d3ca5a8f` of 2026-09-11 (`git log`) [source] |
| C backend | no `nir_opt_gcm`, no linked-VS varying layout in the FS key (`26.0.8:pan_context.h` has no `vs_varying_layout`) [source] | loop-invariant hoisting (`d8c17bac083`), mediump varyings to 16 bit early (`b2c14af8927`), `LD_VAR_BUF` in the FS from the linked VS layout (`pan_context.h:387-392`, `pan_shader.c:625-629`) [source] |
| Modifier preference list | first entry `AFBC 32x8 SPARSE\|SPLIT` (`26.0.8:src/panfrost/lib/pan_format.h:25-30`) [source] | first `AFBC 32x8 SPARSE`, then `32x8 SPARSE\|SPLIT` (`src/panfrost/lib/pan_format.h:26-55`) [source] — same consequence for RGBA8, see P2 |
| Same in both | `nocrc`/`noafbc` flags, BO cache with munmap + madvise, CPU indirect draw on v9, no glthread default, 64 KiB pools, tiler heap 128 MiB, `EARLY_ZS_ALWAYS` ZS preload, GLES 3.1 / GL 3.1 [source, greps of both] | |

About 1465 commits touch `src/gallium/drivers/panfrost`, `src/panfrost/{lib,compiler,model}` between 2026-01-20 and the tree's base (`git log --since`), so the list above is what I looked for, not everything that changed [source].

---

## 1. Topic by topic: what the code does on v9

### 1.1 Transaction elimination (CRC)
- **On by default for v9** in both versions. Off only with `PAN_MESA_DEBUG=nocrc` (`src/gallium/drivers/panfrost/pan_screen.c:55`; `pan_resource.c:790-806`) [source].
- A resource gets a CRC buffer when it is a 2D render target with ≤ 4 bytes/pixel (`pan_resource.c:797-805`); the CRC table lives in the same BO (`pan_resource.c:234,1131`) and, for a scanout dumb buffer, in extra rows at its end (`pan_resource.c:1085-1088`) [source].
- Needs 16x16 tiles (`pan_desc.c:148-149,1274-1275`). On G57 the tile is 16x16 for RGBA8 at 1x and 4x MSAA: tile buffer 16384 B colour / 8192 B Z (`src/panfrost/model/pan_model.c:89-92`), half used for pipelining (`src/panfrost/lib/pan_props.h:47-58`), max effective tile 16x16 below v10 (`pan_props.h:84-93`), `pan_desc.c:617-663` [source].
- **Not usable when the target is AFBC with a superblock wider than the tile** (`pan_desc.c:101-126`, `51-65`) [source]. That is the 32x8 case, see P2.
- State is kept per resource on the CPU (`pan_resource.h:100-101`, `pan_job.c:571`); a CPU write to the resource invalidates it (`pan_resource.c:2333`) [source]. The blob keeps the valid word on the GPU side, in the 64 bytes before the CRC table, and patches FBD word 12 bits 28–31 with a helper shader (job-construction.md §8, V10 [doc]). For GL the CPU-side tracking gives the same result [guess]; upstream now reserves the same 64-byte header for PanVK (`3d52cc03664`, `c328bc0e25b`) [source].
- No expected gap from CRC itself, provided the render target is linear, u-interleaved or 16x16 AFBC.

### 1.2 AFBC
- Enabled iff the kernel's `AFBC_FEATURES` reads 0: `src/panfrost/lib/pan_props.c:92-98`, `pan_device.c:75`, `pan_resource.c:551-553` [source]. `PAN_MESA_DEBUG=noafbc` forces off (`pan_screen.c:1053-1054`) [source].
- Our kernel passes the raw registers: `K:drivers/gpu/drm/panfrost/panfrost_gpu.c:264` (AFBC_FEATURES), `:265-266` (TEXTURE_FEATURES 0–3), `panfrost_drv.c:67-68` [source]. **The MT6789 values are not in any log** (the dmesg line prints L2/Tiler/Mem/MMU only: `dmesg-rc8r.txt:4848`) → to verify on device. The display side decodes AFBC on this SoC (`V:drivers/gpu/drm/mediatek/mediatek_v2/platform/mtk_drm_6789.c:32-45`), so AFBC being fused off in the GPU is unlikely [guess].
- When on, **every** eligible resource defaults to AFBC, textures included: 2D/array/cube, not `PIPE_USAGE_STREAM`, not SNORM, single-sample, larger than 16x16 (`pan_resource.c:536-626`), 16x16 superblock + YTR, tiled headers from 128x128 (`pan_resource.c:774-784`, `632-642`, driconf `pan_afbc_tiled` default true `driinfo_panfrost.h:4`) [source].
- Layered MSAA resources are never AFBC (`pan_resource.c:589-592`) [source].
- Scanout in mode K: the vendor planes are created without a modifier list (`V:drivers/gpu/drm/mediatek/mediatek_v2/v1/mtk_drm_plane.c:844-847`, `format_modifiers = NULL`) [source], so GBM gives the compositor a **linear** buffer: a KMS dumb buffer imported into the GPU (`src/gallium/winsys/kmsro/drm/kmsro_drm_winsys.c:110-114`, `src/gallium/winsys/panfrost/drm/panfrost_drm_winsys.c:45-110`, `pan_resource.c:1040-1046,1056-1112`) [source]. The OVL can read AFBC 1.2 with 32x8 blocks through the vendor `COMPRESS` plane property (`mtk_drm_plane.c:167`, `mtk_disp_bwm.h:10-13`, `mtk_drm_6789.c:32-35`) [source]; whether the Android composer uses it for the blob's output in mode H is not known [guess: likely, that is what the property is for].

### 1.3 Tile size and hierarchy mask
- Tile: 16x16, see 1.1. No choice to make on v9.
- Hierarchy mask (JM): `pan_jm.c:427-432` calls `pan_select_tiler_hierarchy_mask(width, height, max_levels, 0, heap size)`. With `Tiler:0x00000809` (`dmesg-rc8r.txt:4848`) → 8 levels, 512-byte bins (`pan_props.c:28-38`). For 2240x1400: `last_hierarchy_bit = 8`, mask = `0xFF`, nothing disabled (`pan_desc.c:1863-1929`) [source + derived]. All eight levels (16 px … 2048 px) are on.
- Tiler heap: one 128 MiB grow-on-fault BO per screen (`pan_device.c:100-105`), `top = base + size` (`pan_jm.c:416-421`). The blob sets `top` to the first 2 MiB boundary (job-construction.md M6 [doc]). What the blob picks for the mask is not known; the kbase capture would show it (job-construction.md §"기록으로 봐야" [doc]). No evidence of a gap; listed as a capture question.

### 1.4 IDVS
- Always on for v9: every draw is one `MALLOC_VERTEX` job (`pan_jm.c:1009-1014`, `773-845`); the varying shader is dropped when no fragment shader is needed (`pan_jm.c:786-789`) [source]. Off only for the internal XFB variant (`pan_shader.c:125-126`) or `BIFROST_MESA_DEBUG=noidvs` (`src/panfrost/compiler/bifrost/bi_debug.c:24`) [source]. The blob has a second IDVS form (job type 10 with a JIT buffer, job-construction.md V9 [doc]); no sign that it is faster.

### 1.5 Forward pixel kill, early Z
- Early ZS from a per-shader lookup: weak-early when ZS always passes, force-early otherwise, late only for depth/stencil writes, side effects, or discard together with ZS writes (`src/panfrost/lib/pan_earlyzs.c:31-110`; used at `pan_jm.c:590-597`) [source].
- FPK "may kill" when the shader has no depth/stencil/coverage write or discard, every bound RT is written, no alpha-to-coverage, blend does not read the destination (`pan_cmdstream.h:91-107`, `src/panfrost/compiler/pan_compiler.c:314-315`); "may be killed" unless the shader writes memory (`pan_jm.c:603-605`) [source]. This is the full v9 feature set; hidden-surface prepass exists from v13 only (`pan_desc.c:1591-1603`) [source].
- Oddity, not a proven defect: `panfrost_overdraw_alpha()` tests `cbufs[i].texture && !info.enabled` (`pan_cmdstream.h:117-133`), where `info.enabled` means "this RT is written" (`pan_cmdstream.c:4498-4500`). So the flag is checked only for RTs that are **not** written and both overdraw flags come out true for ordinary draws; the comment above the function says the opposite ("all enabled render targets"). Effect on speed unknown [guess: small]. Same code upstream.

### 1.6 MSAA
- `EXT_multisampled_render_to_texture` path resolves at tile write-out (`MALI_MSAA_AVERAGE`, `pan_desc.c:30-47`, cap at `pan_screen.c:740`) [source]. A real multisample renderbuffer is stored with all samples (`MALI_MSAA_LAYERED`) and resolved by a later blit: 4x the write-out (≈ 50 MB per full-screen 4x frame, derived from 2240·1400·4·4) plus one more pass. Qt Quick in Lomiri and glmark2 do not ask for MSAA [guess]; Skia uses the render-to-texture extension when present [guess]. Not ranked.

### 1.7 Preload, damage, partial update, buffer age
- `EGL_KHR_partial_update` is exposed because panfrost implements `set_damage_region` (`src/egl/drivers/dri2/egl_dri2.c:753-754`, `pan_screen.c:1137`); `EGL_EXT_buffer_age` on GBM and Wayland (`platform_drm.c:721`, `platform_wayland.c:2884-2885`), swap-with-damage on Wayland [source]. The blob has partial_update; buffer_age and swap-with-damage come from Android's EGL layer (gles-caps.md:153,157 [doc]).
- On v6+ only the damage **extent** is used (`pan_resource.c:915-918,935-950`); the render area is clamped to it (`pan_job.c:541-556`) [source].
- A colour target is preloaded when it is not cleared and is drawn or read while valid (`pan_job.c:573-579`). The preload is a pre-frame shader with mode `INTERSECT`: only tiles that geometry touches are reloaded (`pan_fb_preload.c:1245-1248`); depth/stencil preload is `EARLY_ZS_ALWAYS`, every tile, with the comment "haven't been benchmarked" (`pan_fb_preload.c:1210-1229`) [source].
- Damage is reset to the full surface after **every** batch submit (`pan_job.c:762-777`), so a mid-frame flush turns a partial frame into a full reload [source].
- With a forced clean-tile write (wide AFBC, P2) `INTERSECT` is turned into `ALWAYS` (`src/panfrost/lib/pan_desc.h:404-412`, `pan_desc.c:1507-1510`) [source].
- The window depth buffer is invalidated at swap, so it is not written out (`src/gallium/frontends/dri/dri_drawable.c:609-614`, `egl_dri2.c:1663`, `pan_resource.c:2454-2478`) [source].
- Qt 5's scene graph clears and redraws the whole window each frame [guess], so preload does not occur for the shell. It matters for clients that redraw partially with buffer age (Chromium on Wayland [guess]).

### 1.8 Draw-call CPU cost
- Per draw on v9: one new 384-byte-class job filled from scratch — primitive, allocation, tiler pointer, scissor copy, the whole draw descriptor, two shader environments (`pan_jm.c:773-845`, `520-680`) [source]. Nothing of the draw descriptor is reused between draws with equal state.
- Descriptor tables are re-emitted only when dirty: textures, samplers, shader, varyings, images, SSBOs (`pan_cmdstream.c:3169-3210`), depth/stencil, blend, vertex buffers (`:3248-3275`) [source].
- `PAN_DIRTY_PARAMS | PAN_DIRTY_DRAWID` is set on every draw (`pan_cmdstream.c:3567`); any uniform change re-uploads sysvals, the UBO table and the pushed words (`pan_cmdstream.c:3212-3216`, `1502-1620`) [source].
- Everything is marked dirty each time a batch becomes current (`pan_job.c:216,230,267`) [source].
- Each texture and buffer used by a draw goes through access tracking with hash lookups when more than one batch is open (`pan_job.c:274-312,378-398`) [source].
- No `u_threaded_context` in the driver (no match for `threaded_context` under `src/gallium/drivers/panfrost`) [source]. glthread is off: the gallium default is false and panfrost does not override it (`src/gallium/auxiliary/pipe-loader/driinfo_gallium.h:3`); and the generic rule switches it off with fewer than 5 big cores, MT6789 has 2 (`src/gallium/auxiliary/util/u_driconf.c:100-105`). The environment variable `mesa_glthread=true` or a drirc app entry still turns it on (`u_driconf.c:107-121`) [source].

### 1.9 Indirect draws
- v9 has no GPU path: `PAN_GPU_SUPPORTS_DRAW_INDIRECT` is `PAN_ARCH >= 10` (`pan_cmdstream.h:26`), so `panfrost_draw_indirect` calls `util_draw_indirect` (`pan_cmdstream.c:3580-3584`), which maps the indirect buffer on the CPU, i.e. flushes and waits for whatever wrote it; `jm_launch_draw_indirect` is `UNREACHABLE` (`pan_jm.c:1035-1041`). `draw_indirect` is still advertised (`pan_screen.c:887`), multi-draw-indirect is not (`:889`) [source]. The blob patches the job on the GPU (PARITY-TICKETS GL-01 [doc]). Qt, glmark2 and Chromium do not use indirect draws [guess]; this is for GLES 3.1 games.

### 1.10 Shader compiler
- No quality level. Debug switches only: `BIFROST_MESA_DEBUG=noopt,nosched,nopsched,inorder,nopreload,noidvs,nosb,nossara,…` (`bi_debug.c:15-31`); `PAN_USE_KRAID=cs,fs,vs,internal,all` (`pan_compiler.c:46-56`); `PAN_MESA_DEBUG=nofp16` turns off 16-bit lowering (`pan_screen.c:52,598-601`) [source].
- C backend pipeline: UBO push, copy-prop, constant folding, modifier propagation, DCE, CSE, push reorder, Valhall instruction selection and constant-to-FAU promotion, pressure scheduling, SSA register allocation (`src/panfrost/compiler/bifrost/bifrost_compile.c:4302-4447`) [source]. UBO 0 and the sysval UBO are pushed, up to 128 words (`pan_shader.c:199-205`, `src/panfrost/compiler/pan_compiler.h:140`) [source].
- No equivalent of the blob's pilot shaders (per-draw precomputation of uniform-only expressions): `nir_opt_preamble` appears only in a comment (`pan_cmdstream.c:1631`) [source]; blob side job-construction.md §5 [doc].

### 1.11 Shader disk cache
- Present: key = NIR hash + shader key, cache identity = renderer name + build id + debug flags + compiler flags (`pan_disk_cache.c:28-40,146-166`) [source]. A cache thread exists in the K boot's shell (`k-round1/k-boot/lomiri-threads.txt`: `lomiri:disk$0`) [doc].
- Fragment shaders that are not separable are compiled when first linked with a vertex shader, not when created (`pan_shader.c:625-629`), so a new program can stall its first draw until the cache is warm [source]. Whether the greeter's user has a writable cache directory is not checked [guess].

### 1.12 Texture and buffer uploads
- AFBC texture: every CPU write goes to a linear staging resource, then a GPU blit, then a flush — **one job submission per upload** (`pan_resource.c:1579-1617`, `2364-2370`). Only after 8 whole-image overwrites does the texture become linear (`pan_resource.c:1954-1989`, threshold `pan_resource.h:14`); partial updates never count (`:1973-1977`) [source]. The blob has upload heuristics by name (`GLES_AFBC_UPLOAD_HEURISTIC`, `GLES_DELAY_AFBC_DECOMPRESSION`; job-construction.md:328 [doc]).
- U-interleaved texture: CPU copy into a temporary buffer, tiled at unmap (`pan_resource.c:1741-1756`, `2395-2415`) [source].
- Writing to a resource that an unsubmitted batch uses: a new BO is taken and, unless the whole resource is discarded, **the whole old BO is copied on the CPU** (`pan_resource.c:1643-1661`, `1697-1700`) [source].
- All panfrost mappings are write-combined on this device: `map_wc = !coherent` (`K:drivers/gpu/drm/panfrost/panfrost_gem.c:262`), `coherent` comes from the device tree (`panfrost_drv.c:625`) and the GPU node has no `dma-coherent` (`V:arch/arm64/boot/dts/mediatek/mt6789.dts:4013-4041`) [source]. Reads from such memory are slow; that hits the copy above, `glReadPixels`, and de-tiling on read (`pan_resource.c:1754`). Cached mappings need uAPI 1.6 (`src/panfrost/lib/kmod/panfrost_kmod.c:326-333`) and the GL driver does not ask for them at all (no `WB_MMAP` under `src/gallium/drivers/panfrost`; PanVK does, `src/panfrost/vulkan/panvk_device_memory.c:112-117`) [source].
- `texture_transfer_modes = 0` (`pan_screen.c:844`): uploads are CPU copies through `transfer_map` [source].

### 1.13 BO cache and madvise
- A BO returned to the cache is first **unmapped** (`pan_bo.c:446-448`), then marked purgeable with a `MADVISE` ioctl (`:262`) and relabelled (`:278`); entries older than about 2 s are freed (`:220-241`) [source].
- Taking one back costs a `WAIT_BO` ioctl (`pan_bo.c:200`, `panfrost_kmod.c:561-578`), a `MADVISE` ioctl (`pan_bo.c:207`, `panfrost_kmod.c:625-637`), an `mmap` (`pan_bo.c:391-396`) and then a page fault for every 4 KiB page touched [source].
- From uAPI 1.4 each label change is one more ioctl (`panfrost_kmod.c:763-788`) — two per BO cycle. **The 1.6 backport will add these** [source].
- Each batch owns a 64 KiB descriptor pool taken at batch start and released at submit (`pan_job.c:68-77`, `137`; `pan_mempool.c:29-53,83-98`) [source]. So one batch = at least 5 system calls for its pool today, 7 after the backport, plus up to 16 page faults, plus two submit ioctls (`pan_jm.c:181-227`) each with a heap allocation for the handle list (`:109-113`) [source + derived].
- Device hint: the shell's render thread in the K boot shows `QSGRenderThread S 377 282` and the Mir thread `45 160` (`k-round1/k-boot/lomiri-threads.txt`) [doc]. If the two numbers are user and system ticks [guess], 43 % of the render thread's CPU time was in the kernel. Which calls is not known: it includes the vendor display commit.

### 1.14 Submission and flush points
- One batch per framebuffer, up to 31 open (`pan_context.h:40-44`); switching FBOs does not flush (`pan_job.c:155-190`) [source].
- A flush of everything: `glFlush`/swap/fence creation (`pan_context.c:59-84`), texture barrier (`:94`), compute dispatch before and after (`pan_cmdstream.c:3839,3849`), memory barrier (`pan_context.c:1023`), primitive-count query (`:877`) [source].
- A flush of the writer or of all users of one resource: reading or writing a resource that a batch touches (`pan_resource.c:1657,1722-1732`), AFBC staging blits (`:1610,2367-2370`), blit feedback loops (`pan_blitter.c:41,79`), occlusion and timer queries (`pan_context.c:829,851,867`) [source].
- A fresh batch for the same FBO: more than 10000 draws (`pan_cmdstream.c:3538-3542`), a change of provoking vertex or point-sprite origin on v9 (`:3546-3552`, `3494-3521`) [source].
- JM submit: vertex/tiler chain and fragment job are two ioctls; a device-wide mutex is held across both when there is a tiler job (`pan_jm.c:181-226`) [source].
- Swap throttles on the previous frame's fence (`src/gallium/frontends/dri/dri_drawable.c:685-701`) [source].

### 1.15 GL version and extensions that push programs to other paths
- GLES 3.1 (no geometry/tessellation), desktop GL 3.1 unless `PAN_MESA_DEBUG=gl3` (`pan_screen.c:781-783`, `53`) [source]; blob: GLES 3.2 (gles-caps.md §1 [doc]).
- No `EGL_EXT_create_context_robustness` on v9 (`pan_screen.c:742`) [source].
- No timer query or shader clock with kernel 1.2 (`pan_screen.c:801-803`, `panfrost_kmod.c:293-302`) [source].
- Context priority: only MEDIUM with kernel 1.2 (`panfrost_kmod.c:304-320`) [source]. The compositor cannot go ahead of clients.
- No base instance / draw parameters on v9 (`pan_screen.c:891-892`), no multi-draw-indirect (`:889`) [source].
- `KHR_blend_equation_advanced` and framebuffer fetch are there (`pan_screen.c:714-716`), so Skia does not need destination copies [source + guess].
- None of these is a speed gap for the three workloads; they decide whether a program runs on panfrost at all.

---

## 2. Findings, ranked

Legend for effect: UI = Lomiri/Qt scene graph at 2240x1400; GM = glmark2-style scenes; CH = Chromium/Electron.
All magnitudes are [guess] unless a derivation is given.

### P1 — AFBC is decided by one unread register; scanout is linear in K
- What: (a) read `AFBC_FEATURES` and `TEXTURE_FEATURES_0..3` once on the device; (b) in K the compositor's output buffer is linear because the vendor planes advertise no modifiers; the OVL could take AFBC 32x8.
- Evidence: 1.2.
- Effect: UI — one uncompressed full-screen write-out is 12.5 MB (2240·1400·4), 753 MB/s at 60 fps, and the display reads the same amount again. AFBC typically halves it for UI content [guess]. Matters if the frame is memory-bound, which the DVFS note suspects at high clock (`k-panfrost-dvfs.md` §6 [doc]). GM same when full-screen. CH little.
- Closes it: kernel work (plane `format_modifiers` + map the modifier to the vendor `COMPRESS` path), then Mir passes modifiers to GBM. Not a Mesa change. But see P2 before doing it: on v9 the 32x8 layout has a cost in Mesa.
- Effort: (a) S, (b) L (vendor driver).

### P2 — Wayland clients get wide-block AFBC window buffers, which switch off CRC and force full write-out on v9
- What: with a modifier list from the compositor, `panfrost_resource_create_with_modifiers` takes the **first** entry of Mesa's preference list that the list contains (`pan_resource.c:1173-1197`). The list starts with the 32x8 layouts (`src/panfrost/lib/pan_format.h:26-35`); for RGBA8/RGBX8 the first valid one is `32x8 | SPARSE | SPLIT`, without YTR (`src/panfrost/lib/pan_afbc.h:740-751`). With 16x16 tiles a 32-wide superblock "exceeds the tile": CRC is refused (`pan_desc.c:120-123`), clean tiles are always written (`pan_desc.c:1347-1361,1378-1401`), preload becomes whole-frame (`pan_desc.h:404-412`), and the reverse-issue-order bit is set (`pan_desc.c:66-86`) [source]. The "only for WSI" optimality test exists (`src/panfrost/lib/pan_mod.c:246-249`) but only PanVK calls it (`src/panfrost/vulkan/panvk_image.c:274-276`; no `test_props` under `src/gallium/drivers/panfrost`) [source]. Mesa's Wayland EGL hands the compositor's modifier list for the format straight to the driver (`src/egl/drivers/dri2/platform_wayland.c:1180-1225`) [source].
- Condition: AFBC on (P1a) and Mir advertises every modifier its EGL reports [guess; to verify with `wayland-info` or `WAYLAND_DEBUG=1`].
- Effect: every Qt/GTK/Chromium **client** window loses transaction elimination and writes all 12 320 tiles each frame (140·88), and a partial redraw reloads the whole buffer. UI: the shell itself is not affected (its output is linear, P1), its clients are. CH on Wayland: affected. GM (drm): not affected.
- Closes it: on arch < 10 prefer 16x16 AFBC for render targets unless the consumer accepts only 32x8 — reorder at `pan_resource.c:1180-1185` or call the mod handler's `test_props`; upstream-able. Quick device A/B without a patch: run one client with `PAN_MESA_DEBUG=noafbc`.
- Effort: S–M.

### P3 — CPU uploads to AFBC textures cost one GPU job each
- Evidence: 1.12 first bullet.
- Effect: CH — largest expected item when raster or video frames are uploaded from the CPU, or a glyph/texture atlas is updated in parts: N uploads = N staging BOs + N blits + N submits. UI: glyph and image atlas growth at start-up and while scrolling new content. GM: `texture` scene set-up only.
- Closes it: do not pick AFBC for a texture that is only a sampler view and is being filled from the CPU (or leave AFBC after the first partial write: count partial writes in `panfrost_should_linear_convert`, `pan_resource.c:1954-1989`), and batch staging blits instead of flushing each (`:2368-2370`). Device A/B: `PAN_MESA_DEBUG=noafbc` for the app.
- Effort: M.

### P4 — CPU reads from write-combined GPU memory
- Evidence: 1.12 third and fourth bullets.
- Effect: CH — `glBufferSubData`/`glTexSubImage2D` on something the current frame already uses copies the whole BO out of uncached memory (a 2048² RGBA atlas is 16 MB). GM — `buffer` scenes with sub-data updates. UI: rare. Also every readback.
- Closes it: after the 1.6 backport, create CPU-read BOs (shadow sources, staging, readback) with the cached-mapping flag and add the cache syncs, as PanVK already does; or avoid the read by keeping a CPU copy of small buffers. Mesa work, M. Kernel 1.6 is a precondition.

### P5 — per-batch fixed cost: unmap/map, madvise, wait, labels, two submits
- Evidence: 1.13.
- Effect: GM — light scenes run at hundreds of fps, so 7–9 system calls plus up to 16 page faults per frame is a visible share [guess: several % to >10 % on the lightest scenes]. CH — one batch per render pass, tens per frame. UI — one to a few batches per frame, small.
- Closes it: keep pool BOs mapped while cached (skip `panfrost_bo_munmap` at `pan_bo.c:448` for mappable non-shared BOs), keep one or two pool BOs per context instead of returning them every batch, skip the label ioctl for cache put/get (`pan_bo.c:278,409`), larger slabs for batch-heavy contexts. Mesa, S–M each, upstream-able.
- Watch: the 1.6 kernel backport makes this worse by two ioctls per BO cycle unless the label calls are dropped first.

### P6 — no application/driver threading
- Evidence: 1.8 last bullet.
- Effect: GM — CPU-bound scenes gain when marshalling moves to a second core [guess: 10–30 % on those scenes, none on fill-bound ones]. CH — the GPU process is single-threaded GL, same reasoning. UI — Qt already has a render thread; gain small, and the two big cores are shared with the GUI thread.
- Closes it: per-program `mesa_glthread=true` (environment or a drirc entry in the port's overlay). No Mesa change. Risk: glthread is not exercised on panfrost upstream [guess]; try per program, not globally.
- Effort: S.

### P7 — shader code quality, and which compiler
- Evidence: 0 (table), 1.10.
- Effect: UI — Qt Quick's shaders are a few instructions each; fill-rate bound, so instruction count matters linearly but the shaders are already minimal [guess: small]. GM — `shading`, `bump`, `refract`, `terrain`, `jellyfish` are shader-bound: this is where the blob's compiler and its pilot shaders can show [guess]. CH — Skia shaders are medium-sized; some.
- Closes it: measure first. Off device: compile the same shader set with 26.0.8's backend, the tree's C backend and Kraid under drm-shim and compare instruction and cycle estimates (`BIFROST_MESA_DEBUG=shaderdb`, `va_perf.c`). On device: one program, three builds. Pilot shaders are a compiler feature of weeks (PARITY-TICKETS MV-14 [doc]).
- Effort: M to measure, XL for pilot shaders.

### P8 — ship GL from the tree instead of 26.0.8
- What it brings: the CRC/empty-tile changes, the compiler changes, plus whatever of P2/P3/P5 we patch. What it risks: Kraid on v9 is three months old (0), and the whole desktop depends on GL.
- Effect: unknown until measured; the CRC change matters only for targets that are not cleared every frame (clients with partial redraw).
- Closes it: build `libgallium` from the tree into a prefix and point one program at it (GBM/EGL/DRI paths in the environment) on the device before replacing anything.
- Effort: L (packaging), verification first.

### P9 — the compositor cannot outrank its clients
- Evidence: 1.15 (priority), PARITY-TICKETS KP-02 [doc].
- Effect: UI under load from a client (a game, glmark2 in a window): the shell's frame waits behind client jobs. Not a throughput gap.
- Closes it: kernel 1.5+ and `EGL_IMG_context_priority` HIGH in qtmir. S after the backport.

### P10 — indirect draws on the CPU
- Evidence: 1.9. Effect: none on the three workloads; large for GLES 3.1 content that uses them (each such draw stalls the pipeline). Closes it: PARITY-TICKETS GL-01 (3–5 days after the PanVK base).

### P11 — small or unproven
- Depth/stencil preload reloads every tile (`EARLY_ZS_ALWAYS`), untested against `INTERSECT` (1.7). Only when ZS is preserved across flushes.
- Damage reset on every submit (1.7): a mid-frame flush defeats partial update.
- `panfrost_overdraw_alpha` condition (1.5).
- Hierarchy mask and heap `top` differ from what little is known of the blob (1.3).
- First-draw compile of linked fragment shaders (1.11).
- Draw descriptor rebuilt per draw (1.8): a memcpy-from-template fast path for unchanged state would cut the per-draw cost; matters only at thousands of draws per frame.
- Geometry shader primitive restart unroll (`pan_jm_poly.c` on `feat/gl-gs-tess`): indexed BO draws with `GL_PRIMITIVE_RESTART_FIXED_INDEX` enabled run `panlib_unroll_restart` as a single 16-lane workgroup that scans the index buffer serially, followed by indirect setup and Suppress Prefetch serialization, even when the index buffer contains no restart index (user index buffers without a restart index skip unroll on the CPU; BO index buffers would need a per-BO cached "contains restart index" bit or parallel unroll).

### Not a gap (checked)
- CRC on v9 is on in both versions for linear/16x16 targets (1.1).
- IDVS, early Z, FPK are used as far as v9 allows (1.4, 1.5).
- Tile size is the hardware maximum (1.1).
- Window depth is discarded at swap (1.7).
- Partial update, buffer age and swap-with-damage are exposed; Mesa has more here than the blob itself (1.7).

---

## 3. Ranking per workload (expected, to be replaced by measurements)

1. **Lomiri / Qt scene graph at 2240x1400** — GPU-bound: fill and memory traffic. Mesa-side order: P1 (AFBC state and linear scanout) > P2 (clients) > P9 (priority under load) > P7 > P5 > P6. The GPU clock (390 → 921 MHz) and DRAM request are outside this note and almost certainly larger than all of these.
2. **glmark2** — mixed: P5 and P6 on the light scenes, P7 on the shader scenes, P4 on `buffer`, P1 when run full-screen on KMS.
3. **Chromium / Electron** — CPU and submission bound: P3 > P4 > P5 > P2 (Wayland window buffers) > P6 > P7.

---

## 4. What can be done before the device

- Patches (Mesa, each small enough to review alone): P2 modifier choice on arch < 10; P3 upload heuristic; P5 keep-mapped cache and label skipping; a drirc/environment entry for P6.
- Counting under drm-shim (the `mesa-feat` harness has `run-shim.sh`): `PAN_MESA_DEBUG=perf` prints every flush reason, "Emulating indirect draw on the CPU", "Transitioning to linear", "resource_modifier_convert" (`pan_job.c:179,236,791,802,833,855`, `pan_cmdstream.c:3584`, `pan_resource.c:1983,1900`). Run the shell's QML, a Qt client, glmark2 scenes and a Chromium content shell against the no-op kernel shim and count batches, staging blits and BO-cache cycles per frame. This gives per-frame counts for P3/P4/P5 without hardware.
- Compiler comparison for P7 as described there.
- The H/K benchmark recipe and scripts (section 5).

## 5. Measuring on the device (one K boot and one H boot)

- Same program on both stacks: `glmark2-es2-wayland` inside the session in H (blob through libhybris) and in K, once `--off-screen` at a fixed size (driver + GPU, no compositor, no vsync) and once full-screen; per-scene numbers, not only the score. `kmscube` and `glmark2-es2-drm` cannot run on the blob, so they compare K against K only.
- Record how the two known numbers were taken: `gpu-panfrost-test` runs `kmscube -D <card>` and `glmark2-es2-drm` with defaults (`overlay/system/usr/libexec/t70pro/gpu-panfrost-test:122-125` [source]); the window size and whether the flip waits for vblank are not in the result line. 37 fps for one cube against a score of 230 suggests the two were not limited by the same thing [guess].
- Hold the GPU clock equal on both sides for the driver comparison, then free it for the system comparison.
- GPU-bound or CPU-bound: panfrost's per-client engine time (profiling switch + fdinfo) and devfreq load in K; in H the vendor utilisation node.
- Frame times for the shell: `QSG_RENDER_TIMING=1` (already proposed in `k-ui-audit/RAW.json` [doc]).
- Kernel share of the render thread: `strace -c -f -p <tid>` for 10 s, ioctl counts by request number (`DRM_IOCTL_PANFROST_SUBMIT`, `MADVISE`, `WAIT_BO`, mmap/munmap) → checks 1.13.
- One-line A/B switches, per program: `PAN_MESA_DEBUG=nocrc`, `=noafbc`, `=perf`; `mesa_glthread=true`.
- Read once: `AFBC_FEATURES`, `TEXTURE_FEATURES_0..3` (the get-param tool of PARITY-TICKETS TL-02), the modifiers Mir advertises, the modifier of a client window buffer.

## 6. Open questions

1. `AFBC_FEATURES` on MT6789 — is AFBC on at all?
2. Does Mir 2.28 advertise the 32x8 AFBC modifiers to clients, and does a Qt client then really allocate `32x8|SPARSE|SPLIT`?
3. Does the Android composer use AFBC for the blob's output in H (the `COMPRESS` plane property)?
4. What limited kmscube to 37 fps: GPU time, the vendor commit path, or the flip wait?
5. Are the two columns in `lomiri-threads.txt` user and system ticks, and which calls make up the system part?
6. Blob hierarchy mask, heap `top`, CRC behaviour with 32x8 AFBC targets — from the kbase capture.
7. Is Kraid or the C backend better on v9 for our shaders?
8. Which DRM device do Wayland clients open in K (panfrost's render node, or the mediatek card through kmsro)? With kmsro and a scanout use flag, a client's window buffer would be a KMS dumb buffer from the vendor display driver (`pan_resource.c:1056-1112`), not a panfrost BO.
