# perf-parity / vk — where PanVK v9 (Job Manager) is expected to be slower than the blob's Vulkan driver

Written 2026-12-02. Read-only work: source and documents only. Nothing was run on the tablet and
nothing was built. Every "effect" number below is an estimate unless it says [doc].

Marks: **[source]** read in code (file:line), **[doc]** from an earlier document, **[guess]** inference.

Trees read
- Mesa: builder `~/src/wt/mesa-feat/wt/jm-query-core`, branch `feat/queries`. HEAD moved while I was
  reading (another session committed): `278f599bfd4` -> `c123acc4dcd` ("panvk/jm: implement timestamp
  queries on v9"). Line numbers are from `c123acc4dcd`. Paths below are relative to
  `src/panfrost/vulkan/` unless they start with `src/`.
- Kernel: `~/ubuntu-touch-t70pro/kleaf/kernel-6.12` (`65216205c`), `drivers/gpu/drm/panfrost`.
- Mir: builder `~/src/mir` (`v2.28.0-5-gbe11f39b42`).
- Port: `~/ubuntu-touch-t70pro` (`0b0199d`).
- Documents: `blob/PARITY-TICKETS.md` (1.1, 1.2, (a)-(c), 3), `blob/notes/job-construction.md`,
  `blob/notes/vulkan-caps.md`, `panvk/REPORT.md`, `panvk/NIGHT-PLAN.md`, `k-panfrost-dvfs.md`,
  `k-vulkan.md`, `k-ui-audit/RAW.json`.

What the K image ships today: `mesa-vulkan-panvk-v9` pinned at `f68fa3c` (the base series, before the
jm-draw-core..queries branches) [source: port `host/build-debs.sh:253-254`]. The per-draw behaviour
described in section 1 is the same there ("Blend/ZSD descriptors are rebuilt per draw" [doc: REPORT 5.5]).

---

## 0. Answer in short

Nothing measured exists for either driver's Vulkan, so this is a ranking of expected gaps.

1. **On-screen only, possibly the largest: the Wayland WSI may copy every frame.** Mesa's Wayland WSI
   decides "same GPU" by comparing the compositor's dmabuf main device with PanVK's own DRM nodes, and
   PanVK reports panfrost's nodes. If Mir's EGL device in K is the MediaTek KMS card, every present goes
   through a full-frame `CmdCopyImageToBuffer` into a linear buffer (section 9). To verify on device.
2. **Batches are strictly serialized, and PanVK makes many of them.** One or two `SUBMIT` ioctls per
   batch, every batch waits for the previous one (queue syncobj + the kernel treating every BO as
   written), one tiler heap reset per batch, a separate batch for every compute dispatch and every
   compute-based copy. The blob submits explicit atom dependencies and per-frame heaps (section 7).
3. **The v9 draw path re-emits state for every draw that the CSF path caches**: blend descriptors,
   depth/stencil descriptor, DCD, and (as a side effect of the blend path) the fragment FAUs. Any
   descriptor bind or vertex-buffer bind re-packs both driver sets (section 1). Matters for
   many-draw workloads, not for vkmark.
4. **Kernel uAPI is 1.2 in the K kernel**: no cached CPU mappings, so all command-buffer descriptor
   memory and all host-visible Vulkan memory are write-combined (section 6). The 1.6 backport branch
   exists [doc: KP-01] and is not in the image.
5. **GPU-side differences that are PanVK-specific**: uniforms are always loaded from memory (no push
   to FAUs, no pilot shaders), no CRC on v9, primitive rotation never allowed (section 10).

Not gaps (blob does the same or less, or the code already handles it): multiview replay per view,
indirect draws through a GPU helper job, geometry shaders as compute chains, MSAA in-tile resolve,
descriptor limits, AFBC with Zink's host image copy, ending occlusion queries (sections 2-5, 10).

---

## 1. Per-draw CPU work on v9 [source]

Entry: `panvk_cmd_draw()` `jm/panvk_vX_cmd_draw_valhall.c:1821-1853` -> `jm_draw_prepare()` 1453-1573 ->
`jm_draw_emit()` 1699-1773 -> `jm_draw_finish()` 1775-1794.

### 1.1 Re-emitted for every draw, no dirty check

| What | Where | Note |
|---|---|---|
| Blend descriptors (`rt_count` x BLEND) | `prepare_blend()` valhall.c:763-794, called at 1549-1552 | Calls `blend_emit_descs()` (`panvk_vX_blend.c:269-450`) every draw: rebuilds the whole `pan_blend_state`, optimizes each equation, and for RTs that need a blend shader does a `vk_meta_lookup_object()` hash lookup (blend.c:78-79) |
| Fragment FAUs (all of them) | `prepare_fs_push_uniforms()` valhall.c:1202-1218 | `blend_emit_descs()` ends with `gfx_state_set_dirty(cmdbuf, FS_PUSH_UNIFORMS)` unconditionally (blend.c:447). Because blend is emitted every draw, the fragment FAU block (`fau.total_count` x 8 bytes) is re-uploaded every draw. Not noted in the earlier documents |
| Depth/stencil descriptor | `prepare_zsd()` valhall.c:796-856, called at 1554 | New allocation + pack every draw |
| DCD | `prepare_dcd()` valhall.c:860-988, called at 1569 | Packed every draw, then copied into each job (1163-1164) |
| Sysval comparison | `cmd_prepare_draw_sysvals()` `panvk_vX_cmd_draw.c:859-1058` | memcmp per sysval; cheap, only marks FAUs dirty when a value a shader reads changed |
| Job | `fill_malloc_vertex_job()` valhall.c:1068-1183 | One MALLOC_VERTEX job per layer/view: memset of the job (1093) + 9 sections. Needed, the job is the draw |

The CSF backend guards the same three descriptors with dirty lists: `csf/panvk_vX_cmd_draw.c:1122-1137`
(blend), `2618-2637` (ZSD), `2940-` (DCD) [source]. The v9 JM path has none. Known for blend/ZSD
[doc: REPORT 5.5, NIGHT-PLAN hw-hardening 5]; DCD and the FAU side effect are additional.

### 1.2 Cached with dirty bits (but the bits are coarse)

| What | Guard | Problem |
|---|---|---|
| VS driver set (16 attribute descriptors + dummy sampler + dynamic buffers + vertex buffers, 32 bytes each) + VS resource table | `vs_desc_dirty()` valhall.c:558-572, emitted by `prepare_vs_driver_set()` 437-511 | Dirty on VI, VB, VS **or DESC_STATE**. All 16 attribute slots are packed every time, used or not (464-477). `CmdBindVertexBuffers2` sets VB dirty without comparing (`panvk_vX_cmd_draw.c:1094`) |
| FS driver set (varying attribute descriptors + sampler + dynamic buffers) + FS resource table | `prepare_fs_desc()` valhall.c:700-721 | Dirty on FS or DESC_STATE. `prepare_vs_driver_set()` itself sets DESC_STATE (509), so an FS rebuild always follows a VS rebuild |
| DESC_STATE | set by every `CmdBindDescriptorSets2KHR` (`panvk_vX_cmd_desc_state.c:365-386`, "TODO: Invalidate only if the shader tables are disturbed" at 372), every push-descriptor write (425, 466) and every `CmdSetDescriptorBufferOffsets2EXT` (482) | No check that the set changed or that this shader uses it. So one descriptor bind = both driver sets + both resource tables re-emitted, although on Valhall only the resource table (16 bytes per set) depends on which set is bound |
| VS FAUs | `hw_vs_push_uniforms_dirty()` valhall.c:158-170 | Whole block re-uploaded when any used sysval or push constant changes. `CmdPushConstants2KHR` marks dirty by stage flags without comparing data (`panvk_vX_cmd_push_constant.c:98-118`). `first_vertex`/`base_instance` are sysvals (cmd_draw.c:870-871): a changing `vertexOffset` re-uploads VS FAUs if the shader reads `gl_VertexIndex`/`gl_BaseVertex` |
| Base instance | `BASE_INSTANCE` dirty when `firstInstance` changes (valhall.c:1531-1534) | With per-instance attributes this re-emits the whole VS driver set (563-565), because the base instance is folded into attribute offsets (388-392). The blob writes `firstInstance` into the job's instance-offset field instead [doc: job-construction 3.5, proven] |
| Push descriptor sets | `cmd_prepare_push_descs()` desc_state.c:336-363 | Copied to GPU memory once per change; fine |

Sizes: `PANVK_DESCRIPTOR_SIZE` 32 (`panvk_descriptor_set_layout.h:22`), `MAX_VS_ATTRIBS` 16
(`panvk_shader.h:32`). A draw that binds a new vertex buffer and a new descriptor set therefore writes
roughly: VS driver set (17 + dyn + vbs) x 32 = 600-700 B, FS driver set 100-350 B, two resource tables
64-128 B each, blend 16 B x RTs, ZSD, FS FAUs, VS FAUs, job 384 B [doc: NIGHT-PLAN "잡 384바이트"]
= about 1.5-2 KiB per draw [guess, from the sizes above].

### 1.3 Viewport, scissor

No viewport descriptor on v9. The scissor is packed into each job (`emit_scissor()` valhall.c:990-1023);
the viewport transform is sysvals, updated only when the dynamic state is dirty (cmd_draw.c:891-961). No gap.

### 1.4 FAU upload detail

`prepare_push_uniforms()` (`panvk_vX_cmd_push_constant.c:10-78`) builds the block directly in GPU memory and,
for immediates, does a read-modify-write on it (71-73). With the K kernel that memory is write-combined
(section 6), so that read is an uncached read. Small, but it is in the per-upload path.

### 1.5 Variants compiled at draw time

Shaders (including position/varying IDVS variants and the compute variant of a vertex shader) are compiled
when the shader object or pipeline is created, with a disk cache (`panvk_physical_device.c:166`). At draw
time only two things can compile, once per key: blend shaders (`get_blend_shader()` blend.c:50-117) and
frame (preload/resolve) shaders at batch close (`panvk_vX_cmd_frame_shaders.c:203-268`). Precompiled
kernels are binaries (`panvk_vX_precomp_cache.c:47-80`). No draw-time gap beyond first use.

---

## 2. Batches: what splits them and what a split costs [source]

A batch = one vertex/tiler/compute job chain + one fragment job chain (`jm/panvk_cmd_buffer.h:55-`).

| Cause | Where | Inside a render pass? |
|---|---|---|
| `vkCmdBeginRendering` closes any open batch; `vkCmdEndRendering` closes the pass's batch | valhall.c:2029-2030, 2064-2065 | One batch per render pass at least |
| Job index limit (16-bit, 65534 jobs per chain) | `panvk_jm_reserve_jobs()` `jm/panvk_cmd_jobs.h:139-155` | Yes, but needs ~65k jobs |
| `vkCmdPipelineBarrier2` with a batch open | `jm/panvk_vX_cmd_buffer.c:464-480` | Yes: any barrier inside a pass splits it ("FIXME: We can probably do better with a CacheFlush job") |
| Every `vkCmdDispatch*` | `jm/panvk_vX_cmd_dispatch.c:124-125` (close + open) and 296 (close) | Not allowed in a pass; **one batch per dispatch** |
| Compute-based copies and `vkCmdUpdateBuffer` (vk_meta -> dispatch) | `panvk_vX_cmd_meta.c:429-440, 561-577, 630-643` | One batch per copy region group |
| Graphics-based copies, blits, image clears | vk_meta render passes (`panvk_vX_cmd_meta.c:318-427, 718-763`) | Each is its own render pass = batch |
| Events: set/reset close the batch; wait closes if non-empty | `jm/panvk_vX_cmd_event.c:19-70` | Outside passes only |
| Geometry-shader draws that use the poly heap: every 1024 draws | `jm/panvk_cmd_poly.h:109`, `jm/panvk_vX_cmd_draw_poly.c:898-901` | Yes (GS is hidden by default) |
| Query reset / copy when deferred writes are pending | `jm/panvk_vX_cmd_query.c:83-90, 126, 562` | Outside passes only |
| Ending an occlusion query | No longer splits (availability is written behind the batch) `jm/panvk_vX_cmd_query.c:428-449` | Fixed on this branch |
| Deferred query/timestamp writes | Up to 2 extra job chains after the batch they belong to (`jm/panvk_vX_cmd_buffer.c:228-268`) | Extra submits, no framebuffer cost |
| `vkCmdClearAttachments` | A draw inside the pass (`panvk_vX_cmd_meta.c:344-385`) | No split |

Cost of a mid-pass split: the closed batch stores **all** attachments (`fb.spill.store`) and the next batch
preloads **all** of them through frame shaders (`fb.spill.load`) (`jm/panvk_vX_cmd_buffer.c:140-145`,
`panvk_vX_cmd_draw.c:206-207`). Plus a new FBD, tiler context, TLS and two more submits.

Load/store ops are honoured: `DONT_CARE`/`NONE` loads skip the preload except `DONT_CARE + STORE_OP_NONE`,
which forces one (`panvk_vX_cmd_draw.c:20-51`); `storeOp != STORE` skips the write-back (210-213).

---

## 3. Descriptor sets, push constants [source]

- `vkUpdateDescriptorSets`: plain 32-byte memcpy of prebuilt descriptors into the pool BO
  (`panvk_vX_descriptor_set.c:61-77, 104-268`), then a cache flush that is a no-op without cached mappings
  (1032-1054; `src/panfrost/lib/kmod/pan_kmod.c:228-230`). Cheap.
- Copies (`VkCopyDescriptorSet`) **read** the source set from GPU memory (`panvk_descriptor_set_copy()`
  820-899). Write-combined memory on the K kernel -> slow reads.
- Descriptor pool = one BO sized for the whole pool, sets carved with a VMA heap (432-466, 591-660).
- Binding: `CmdBindDescriptorSets2KHR` 365-386, push descriptors 336-363 and 414-469, descriptor-buffer
  offsets 471-507, resource table 258-333, all in `panvk_vX_cmd_desc_state.c`.
- Limits on v9: 7 sets, 2^20 descriptors per set and per stage, update-after-bind for all types,
  descriptor buffers, mutable descriptors (`panvk_descriptor_set_layout.h:40, 67-72`, `panvk_shader.h:49-54`,
  `panvk_vX_physical_device.c:171-173, 200, 406-426, 1131-1171, 1374-1384`). Blob: 7 sets, 2^23, no
  descriptor buffer [doc: vulkan-caps 6, 11]. **No limit here forces a slow path in DXVK or Zink.**
  Smaller than the blob: dynamic buffers 16/8 (blob 32/32), vertex bindings/attributes 16/16 (blob 32/32)
  [doc: vulkan-caps 6; source: `panvk_cmd_draw.h:31`, `panvk_vX_physical_device.c:951-952`].
- Zink picks descriptor-buffer mode automatically on PanVK v9 (`src/gallium/drivers/zink/zink_screen.c:4168-4178`;
  PanVK has `EXT_descriptor_buffer` and `EXT_non_seamless_cube_map`, lines 173 and 199). In that mode
  every descriptor change is a `CmdSetDescriptorBufferOffsets2EXT`, i.e. DESC_STATE dirty, i.e. section 1.2.
- Push constants: 256 bytes (same as blob), stored in FAUs with the sysvals; see 1.2.

---

## 4. Indirect draws [source]

- One helper COMPUTE job per array of draws (one invocation per draw, up to 256 draws per helper:
  `jm/panvk_cmd_jobs.h:289-301`), then `draw_count x layer_count` MALLOC_VERTEX jobs, all but the last with
  Suppress Prefetch (`emit_indirect_draws()` valhall.c:1626-1697, helper 1288-1352, array 266-282 of cmd_jobs.h).
- Each draw of the array gets its own VS FAU block (per layer if the shader reads the layer)
  (`prepare_indirect_hw_vs_faus()` 1235-1281) and, when there are per-instance attributes, its own copy of the
  VS driver set and resource table (`prepare_vs_desc()` 587-611).
- After an indirect draw the VS FAUs and BASE_INSTANCE are left dirty (1785-1793): the next draw re-uploads.
- `multiDrawIndirect` and `drawIndirectCount` are **not exposed on v9** on this branch
  (`panvk_vX_physical_device.c:327, 395`, `maxDrawIndirectCount` 1 at 1007), although the draw path already
  takes arrays. So an application issues one call per draw: **2 jobs per indirect draw** (helper + draw).
- Blob: same design (helper compute job patches the Malloc Vertex job, no CPU readback) [doc: job-construction 0.1-0.2,
  proven]; whether it batches several draws into one helper is unproven [doc: PARITY 1.5]; it has no
  multi-draw-indirect either [doc: PARITY 1.1]. **Expected parity**, except the per-draw driver-set copies
  that the blob avoids by using the instance-offset field.

## 5. Multiview, layers, MSAA [source]

- Multiview: the draw is replayed once per view: one MALLOC_VERTEX job, one tiler context, one FBD and one
  fragment job per view (valhall.c:1494-1501, 1587-1618; `jm/panvk_vX_cmd_buffer.c:168-201, 328-402`); VS FAUs
  re-uploaded per view if the shader reads the view index (1591-1600). The blob also emits one Malloc Vertex
  job per view, up to 8 [doc: job-construction 4.1, proven]. **No gap expected.**
- Layered rendering without multiview: only layer 0 unless the vertex shader writes `gl_Layer`; then the draw
  is replayed on every layer with a primitive filter (1494-1501). 6x vertex/tiler work for a cube map. The
  blob's approach is unknown [guess].
- MSAA: resolve is folded into the tile store when the multisampled attachment is not stored
  (`panvk_vX_cmd_draw.c:243-260`, `GENX(pan_fb_fold_resolve_into_store)` at 715-717). If the application stores
  the multisampled attachment **and** resolves, a separate vk_meta resolve pass runs after the pass
  (261-267; `panvk_vX_cmd_meta.c:765-888`): one more batch that samples the MSAA image. No lazily allocated
  memory type, so MSAA attachments always have real pages [doc: MV-07]. Tile size shrinks with sample count in
  shared code (`panvk_vX_cmd_draw.c:747-771`).

---

## 6. Memory: pools, BO reuse, tiler heap [source]

- Command-buffer descriptor pool: 64 KiB slabs, one BO each, recycled through the command pool's free list
  on reset (`jm/panvk_vX_cmd_buffer.c:567-577`, `panvk_mempool.c:37-121, 217-245`). At ~1.5-2 KiB per draw a
  5000-draw command buffer is ~120-160 BOs [guess].
- Cached CPU mappings need panfrost uAPI 1.6 (`src/panfrost/lib/kmod/panfrost_kmod.c:325-331`,
  `panvk_device.h:170-195`). The K kernel reports **1.2** (`drivers/gpu/drm/panfrost/panfrost_drv.c:599-600`).
  So today: descriptor pools, descriptor-set pools and the only host-visible memory type are write-combined;
  the `HOST_CACHED` type is absent (`panvk_physical_device.c:259-279`). Writes are fine; reads (readbacks,
  `vkCopyDescriptorSet`, the FAU read-modify-write) are slow. Blob has a `HOST_CACHED` type [doc: vulkan-caps 8].
  With 1.6, `vkEndCommandBuffer` flushes every pool BO in full (`jm/panvk_vX_cmd_buffer.c:459`,
  `panvk_mempool.c:265-277`): a cost that scales with pool size, from user space on arm64.
- `VkDeviceMemory`: one kernel BO per allocation, no BO cache (`panvk_device_memory.c:120, 257`).
- Tiler heap: one 128 MiB BO per device, allocate-on-fault (`panvk_vX_device.c:587-594`), kernel grows it
  2 MiB per GPU page fault and never shrinks it (`panfrost_mmu.c:542, 570, 637`). Every batch starts again at
  the bottom of the same heap (`jm/panvk_vX_cmd_buffer.c:355-360`). Steady state: no faults, no cost. A frame
  whose polygon lists exceed 128 MiB faults (no recovery). The blob uses per-frame growable JIT regions with
  an error flag [doc: job-construction 4.2-4.3]. **The single heap is why two batches can never overlap** (section 7).
- Poly heap (GS only): 128 MiB, same scheme (`panvk_device.h:31`, `panvk_vX_device.c:123-156`).

---

## 7. Queue submission [source]

`panvk_per_arch(gpu_queue_submit)` `jm/panvk_vX_gpu_queue.c:235-328`, `panvk_queue_submit_batch` 34-156.

- Per batch: one `DRM_IOCTL_PANFROST_SUBMIT` for the vertex/tiler/compute chain (71-84) and one for the fragment
  chain (110-128). Per signalled semaphore/fence: export + import + close, 3 syscalls (158-179, 319-325). No
  waits in the submit path (the `sync_wait` at 86-89 is debug only). No submit thread.
- **Everything is serialized.** `in_fences[0]` is always the queue syncobj (244, 306) and each submit writes
  it back as `out_sync` (77, 114): batch N+1's tiler chain waits for batch N's fragment chain. Independently,
  the kernel adds every BO of a submit as an exclusive (write) dependency ("panfrost always uses write mode
  in its current uapi", `panfrost_job.c:261-279, 289`), and every PanVK submit lists the device-wide
  sample-positions BO (289) and the tiler heap (286-287).
- Every batch lists **all** BOs of the command buffer's three pools ("FIXME: should be done at the batch
  level", 258-275), with an O(n^2) de-duplication (292-300). Kernel work per submit is proportional to that
  list (lookup, reservation lock, dependency, fence), twice per batch.
- Re-submitting a command buffer: clears the first 16 bytes of every job, resets tiler descriptors, flushes
  the whole pool (46-65).
- Queue priority: only MEDIUM (343-344).

Blob [doc: job-construction 9.3]: atoms carry explicit `pre_dep` only, up to 256 atoms per `JOB_SUBMIT` ioctl,
tiler heap from a JIT region. So the blob can run the vertex/tiler atoms of frame N+1 on job slot 1 while
frame N's fragment atom runs on slot 0, and can hand the kernel a whole frame in one call. PanVK cannot, by
design (heap reset per batch) and by kernel uAPI. The same kernel limit applies to the GL driver
(`src/gallium/drivers/panfrost/pan_jm.c:109-146`) [source]; what is PanVK-specific is the number of batches.

Effect [guess]: GPU-bound, the overlap is worth at most T_tiler/(T_tiler+T_fragment); small for
fragment-bound full-screen scenes, larger for vertex-heavy ones. The second cost is latency: each job chain
is a kernel scheduler round trip (interrupt -> fence -> scheduler -> register write) during which the GPU
idles; it multiplies with the batch count (render passes + copies + dispatches + deferred-write chains).

---

## 8. Secondary command buffers [source]

Secondaries are recorded into a `vk_cmd_queue` and replayed into the primary at `vkCmdExecuteCommands`
(`jm/panvk_vX_cmd_buffer.c:555`, `panvk_vX_device.c:473-476`). Every command is recorded twice. The blob has
real secondaries (an `EXECUTE_SECONDARY` helper copies tiler state) [doc: job-construction 4.3].
`EXT_nested_command_buffer` is v10+ only (`panvk_vX_physical_device.c:197`). Low priority: vkmark, Zink and
DXVK do not depend on secondaries.

---

## 9. WSI: what a Wayland client under Lomiri (K) gets [source + to verify on device]

- PanVK uses Mesa's common WSI. `VK_KHR_wayland_surface` is a build-time switch, not a per-architecture one
  (`panvk_instance.c:116-117`); the package is built with Wayland (it fetches wayland-protocols)
  [source: port `host/build-debs.sh:558-559`; doc: k-vulkan 2]. So yes on v9.
- Modifiers: `supports_modifiers = true` (`panvk_wsi.c:58`); PanVK picks AFBC for images it may
  (`panvk_image.c:180-213, 353`), so swapchain images can be AFBC if the compositor's dmabuf formats allow it.
- Mir 2.28 here exposes linux-dmabuf v5 with feedback (`~/src/mir/src/platform/graphics/linux_dmabuf.cpp:1413`),
  and sends as main device the DRM device file of **its EGL display** (922-925, 1442-1464). Mesa returns the
  primary node of the EGL device for that (`src/egl/main/egldevice.c:361-365`).
- Mesa's Wayland WSI sets `same_gpu` by comparing that device with the Vulkan device's primary/render nodes
  (`src/vulkan/wsi/wsi_common_wayland.c:1721, 1769-1776`). PanVK reports **panfrost's** nodes
  (`panvk_physical_device.c:116-129`, `panvk_vX_physical_device.c:1471-1479`). `can_present_on_device`
  (`panvk_wsi.c:28-41, 59-60`) is not consulted on Wayland, only for X11 and KHR_display (grep in `src/vulkan/wsi`).
- If they differ: `same_gpu = false` (wsi_common_wayland.c:4015) -> `wsi_drm_image_needs_buffer_blit()` returns
  true (`src/vulkan/wsi/wsi_common_drm.c:909-917`) -> every present does `CmdCopyImageToBuffer` of the whole
  image into a linear buffer (`src/vulkan/wsi/wsi_common.c:3300`). In PanVK that is a vk_meta compute copy:
  its own batch, 2240x1400x4 = 12.5 MB per frame, and the compositor then samples a linear buffer.
- Which device Mir's EGL display is on in K (the MediaTek card through kmsro, or panfrost's own card) is not in
  any log [doc: k-ui-audit RAW.json, finding "linux-dmabuf enabled" unknown]. **Open question 1.**
- `VK_KHR_display`: `wsi_device_init(..., display_fd = -1, ...)` (`panvk_wsi.c:50-54`): no direct display
  without `EXT_acquire_drm_display` [doc: NIGHT-PLAN fact 11].
- Mode H for comparison: Vulkan clients go through the hybris-vulkan wrapper ICD over the blob [source: port
  `README.md:89-92`], not the blob's own WSI. Its presentation cost is unknown; the blob baseline for
  on-screen Vulkan is therefore "blob + wrapper", and offscreen (vkmark headless) is the clean comparison.

---

## 10. GPU-side differences specific to PanVK [source]

- **Uniforms**: FAUs hold only sysvals and push constants (`panvk_vX_cmd_push_constant.c:55-63`); nothing sets
  `fau.pushable_ubos` in PanVK (only gallium does: `src/gallium/drivers/panfrost/pan_shader.c:199-202`). Every
  UBO read is a descriptor-indirected memory load in the shader. Vulkan cannot push UBO contents from the CPU
  at record time; the blob solves this with pilot shaders that run on the GPU per draw [doc: job-construction 5,
  likely]. Ticket MV-14.
- **CRC (transaction elimination)**: enabled only for `arch >= 10` (`panvk_image.c:472-474`). Ticket MV-09.
- **Primitive rotation**: `allow_rotating_primitives = false` always (valhall.c:1103-1105); gallium allows it
  without flat shading (`src/gallium/drivers/panfrost/pan_cmdstream.h:312-318`, `pan_jm.c:731`). Effect unknown.
- **AFBC** is refused when storage or host-copy usage is requested (`panvk_image.c:189-192`). Checked and
  **not a gap for Zink**: PanVK reports `optimalDeviceAccess = false` for such images
  (`panvk_physical_device.c:1688-1694`) and Zink then drops the host-transfer usage
  (`src/gallium/drivers/zink/zink_resource.c:737-739, 810-815`). An application that asks for host-transfer
  usage without that query gets uncompressed textures.
- Everything else on the GPU side (IDVS through MALLOC_VERTEX, early-ZS table, forward pixel kill, tile size,
  hierarchy mask, frame shaders, the Kraid compiler) is shared with or equal to the GL driver.

Cross-cutting, not PanVK's: GPU clock capped at 921 MHz by default [doc: k-panfrost-dvfs]; kernel scheduling
latency per job chain; display path.

---

## 11. Ranking by workload

Scale: effect is relative to PanVK's own frame time. All [guess] unless marked.

### (1) vkmark scenes
Few draws per frame, one render pass, fragment-bound at 2240x1400; command buffers are recorded once and
re-submitted [guess, from memory of vkmark's sources: check], so record-time costs do not count.

1. VK-01 WSI copy per present (on-screen runs only; none for `--winsys headless`).
2. GPU clock and governor (cross-cutting).
3. VK-07 batch serialization / no tiler-fragment overlap (mostly the `vertex` scene).
4. VK-11 uniforms from memory (shading, effect2d scenes).
5. VK-08 per-frame submit cost (2 ioctls + 3 syscalls per signal) at high frame rates.
6. VK-12 primitive rotation (unknown sign and size).
Not relevant: per-draw CPU, descriptor updates, indirect draws, kernel 1.6.

### (2) Zink / GL-on-Vulkan desktop applications
Note: in K the port keeps GL programs on native panfrost GL and GTK4 on its GL renderer; Zink on PanVK v9 is
OpenGL 2.1 today [source: port `overlay/system/usr/share/t70pro/gfx-mode-kms-vulkan.env:16-24`].

1. VK-06 + VK-07 batch count and serialization (FBO switches, uploads, copies).
2. VK-02 + VK-03 per-draw CPU (descriptor-buffer offsets set per draw -> both driver sets).
3. VK-05 kernel 1.6 (readbacks, buffer maps that read).
4. VK-01 WSI copy.
5. VK-10 CRC (partial redraws).

### (3) DXVK-style (many draws, many descriptor updates)
Real DXVK does not start on either driver (missing multiDrawIndirect, BC, clip distance... on both)
[doc: PARITY 1.1, REPORT 6.4]. Ranking for that style of engine:

1. VK-02 per-draw re-emission without dirty checks; VK-03 coarse descriptor/vertex-buffer dirtiness; VK-04 base instance.
2. VK-09 descriptor pool volume: 64 KiB slabs, all BOs listed on every batch.
3. VK-06 + VK-07 batches.
4. VK-13 indirect draws: 2 jobs per draw without multi-draw; per-draw FAU and driver-set copies.
5. VK-05 kernel 1.6.
6. VK-14 MSAA store + resolve as a separate pass; VK-15 secondaries recorded twice.

---

## 12. Items

Effort: S <= 2 days, M <= 1 week, L <= 3 weeks, XL more. "Before device" = can be done and checked on the
panfrost drm-shim (CPU side and job dumps only; the shim executes nothing).

| id | What | Effort |
|---|---|---|
| VK-01 | Wayland WSI: avoid the per-present copy on a split display/render SoC | S-M |
| VK-02 | v9 draw path: dirty-gate blend, ZSD, DCD; stop re-uploading FS FAUs | S |
| VK-03 | Finer DESC_STATE: resource table only on set rebind; cache packed vertex attributes | M |
| VK-04 | Base instance through the job's instance-offset field (blob's way) | M (needs device) |
| VK-05 | Kernel panfrost uAPI 1.6 in the K image; FAU build without read-back | S |
| VK-06 | Do not open a batch per dispatch / compute copy: chain them | M-L |
| VK-07 | Overlap tiler(N+1) with fragment(N): per-batch tiler heaps + kernel BO read/explicit-sync + queue deps | XL |
| VK-08 | Submit path: fewer syscalls per frame | S-M |
| VK-09 | Descriptor pool: larger slabs, per-batch BO lists | S |
| VK-10 | CRC on v9 (= MV-09) | M |
| VK-11 | Uniform values in FAUs (pilot-shader-like) (= MV-14) | XL |
| VK-12 | Allow primitive rotation when no flat varyings | S |
| VK-13 | Expose multi-draw-indirect on v9 (path exists); coalesce single indirect draws | M |
| VK-14 | In-tile resolve also when the MSAA attachment is stored | M |
| VK-15 | Native secondary command buffers on JM | L |
| VK-16 | Measurement: record-time microbenchmark on the shim + device steps | S |

### Item details

**VK-01 · Wayland WSI copy per present** (S-M)
- What: first confirm on device which path is taken. If it copies: in `src/vulkan/wsi/wsi_common_wayland.c`, when
  the device numbers differ, also accept the compositor's device if `wsi->can_present_on_device()` says yes
  (PanVK already answers yes for platform-bus devices), so the swapchain is exported directly with modifiers.
- Effect: on-screen Vulkan clients only. Removes one full-frame compute copy (12.5 MB) and one batch per
  present, and lets the swapchain be non-linear/AFBC. Size unknown; the only number around, "about 4 ms per
  full-screen pass at 390 MHz", was judged unsupported by its own review [doc: k-ui-audit finding 3].
- Verify on device: `wayland-info` main device vs `stat /dev/dri/*`; `vkmark --winsys wayland` with and without
  `MESA_VK_WSI_DEBUG=buffer`; after the fix one or two fewer SUBMIT ioctls per frame.
- Risk: Mir must import the non-linear buffer through panfrost GL (expected to work, same Mesa); a direct
  scanout of client buffers on the MediaTek planes is Mir's decision and a separate path.
- Before device: the patch and a build with `-Dplatforms=wayland`; a VM has one device and cannot show the split.

**VK-02 · Dirty-gate blend, ZSD and DCD on v9** (S)
- What: in `jm/panvk_vX_cmd_draw_valhall.c`, keep the last blend/ZSD addresses and the packed DCD in the command
  buffer state, rebuild on the dirty lists the CSF path uses, and call `blend_emit_descs()` only then (which also
  stops forcing `FS_PUSH_UNIFORMS`).
- Effect: many-draw workloads. Per draw it saves the blend-state rebuild, 16 B x RTs, the ZSD and the whole
  fragment FAU block. [guess] 0.3-1 us and 100-400 B per draw; 5000 draws -> 1.5-5 ms of one core per frame.
  vkmark: none.
- Verify on device: dEQP-VK `dynamic_state`, `pipeline.*.blend`, `depth`, `stencil`, `extended_dynamic_state`
  unchanged; frame time of a many-draw client; `perf`.
- Risk: a state change missing from a dirty list = stale descriptor = wrong rendering. Descriptor memory itself
  stays valid across batches (pools are reset only with the command buffer, `jm/panvk_vX_cmd_buffer.c:499-501`).
- Before device: shim: pandecode of the smoke test must show the same descriptor contents; VK-16 microbenchmark.

**VK-03 · Finer descriptor/vertex dirtiness** (M)
- What: skip `CmdBindDescriptorSets` that binds the same set with the same dynamic offsets; on a set change
  rewrite only the resource table unless dynamic buffers used by that stage changed; keep the 16 packed
  attribute descriptors and memcpy them when only vertex buffers or dynamic buffers changed. Shared code
  (`panvk_vX_cmd_desc_state.c`), so CSF benefits and it can go upstream.
- Effect: Zink in descriptor-buffer mode and DXVK-style binds: [guess] 0.7-1 KiB and 0.5-1.5 us per draw.
- Verify on device: dEQP-VK `binding_model.*`, `descriptor_indexing.*`, `draw.*`; `perf`.
- Risk: medium; touches the path every draw of every Valhall GPU uses.
- Before device: shim traces + VK-16.

**VK-04 · Base instance in the job's instance-offset field** (M, device needed)
- What: the MV-02 experiment (2): write `firstInstance` to the MALLOC_VERTEX instance offset as the blob does,
  drop the fold into attribute offsets, and with it the VS driver-set rebuild on every `firstInstance` change
  and the per-draw driver-set copies of indirect draws.
- Effect: instanced draws with varying `firstInstance`, instanced indirect draws: >= 600 B and the attribute
  packing per draw. Share of real workloads unknown.
- Verify on device: dEQP-VK `draw.*instanced*`, `vertex_attribute_divisor` (divisors and `gl_InstanceIndex`).
- Risk: hardware semantics of that field with divisors are unknown [doc: MV-02].
- Before device: implement behind a debug flag, decode on the shim.

**VK-05 · Kernel uAPI 1.6 in the K image** (S, the branch exists)
- What: KP-01 (full kernel build, image). Mesa side: build the FAU block in a local array and copy it once
  (removes the read-modify-write at `panvk_vX_cmd_push_constant.c:71-73`).
- Effect: reads of mapped Vulkan memory and of driver pools [guess] several times faster (cached vs
  write-combined); a `HOST_CACHED` memory type appears. Zink read-backs and buffer maps, staging read-backs.
  vkmark frame rate: none.
- Verify on device: vulkaninfo memory types, driver version 1.6, a map-and-memcpy read-back timing.
- Risk: the backport has only been module-built [doc: KP-01].

**VK-06 · One job chain for consecutive dispatches and compute copies** (M-L)
- What: do not close/open a batch around every dispatch (`jm/panvk_vX_cmd_dispatch.c:124-125, 296`); queue them
  on the open chain with dependencies and close at the next render pass or at the end.
- Effect: frames with many uploads/copies/dispatches (Zink, DXVK-style): N batches -> 1, i.e. N-1 fewer SUBMIT
  ioctls and kernel job round trips during which the GPU idles. [guess] 50-200 us each. vkmark: none.
- Verify on device: dEQP-VK `compute.*`, `api.copy_and_blit.*`, `memory.pipeline_barrier.*`; SUBMIT count per frame.
- Risk: whether a later job of the same chain sees what an earlier compute job wrote without a cache flush is
  a hardware fact not yet checked [doc: NIGHT-PLAN 5]; may need CACHE_FLUSH jobs.
- Before device: shim pandecode shows one chain with the right dependencies.

**VK-07 · Let tiler work of batch N+1 overlap fragment work of batch N** (XL)
- What: per-batch tiler heaps (pool of heap BOs); a way in this project's panfrost to not serialize jobs that
  only share read-only BOs (BO access flags or an explicit-sync-only submit); queue dependencies per slot
  instead of one syncobj; no device-wide BO in every list.
- Effect: GPU-bound work, at most T_tiler/(T_tiler+T_fragment): [guess] under 5% for full-screen fragment-bound
  vkmark scenes, 10-25% when vertex-heavy. Helps GL too if the kernel part is shared.
- Verify on device: scheduler tracepoints show both job slots busy at once; vkmark `vertex`; dEQP without faults.
- Risk: high. Heap lifetime bugs fault the GPU; the uAPI change is not upstream; a 2-core G57 may gain little.
- Before device: design; read the blob's atom timing from the kbase recordings to see how much it overlaps.

**VK-08 · Fewer syscalls per submit** (S-M)
- What: export the queue's sync file once per submit and import it into all signals; drop the sample-positions BO
  when the batch has no MSAA; optionally move submission to the common threaded queue mode.
- Effect: per frame 2 SUBMIT + 3 syscalls per signalled object; [guess] 50-150 us CPU per frame, a few percent
  at vkmark's high frame rates, nothing at 60.
- Verify on device: `strace -c`; vkmark headless.
- Risk: low.

**VK-09 · Descriptor pool slabs and BO lists** (S)
- What: larger slabs (first slab small, then 512 KiB-1 MiB) and/or remember which pool BOs a batch touched and
  list only those.
- Effect: many-draw frames: BOs per submit from 120-160 to ~10-20; kernel time per submit is proportional and
  paid twice per batch. [guess] 0.5-2 ms per frame at 30 batches.
- Verify on device: time in the SUBMIT ioctl (`perf`, `strace -T`).
- Risk: low; more slack memory per command buffer.

**VK-10 · CRC on v9** (M) = MV-09 [doc: 3-5 days]. Effect: partial redraws (desktop UI); vkmark about none.

**VK-11 · Uniform values in FAUs** (XL) = MV-14 [doc: >= 15 days]. Effect unknown; bound it first by counting
UBO loads in the fragment shaders of the target scenes (can be done on the builder from shader dumps).

**VK-12 · Primitive rotation** (S). Set `allow_rotating_primitives` as gallium does (no flat varyings, not
lines). Effect unknown and possibly zero; check dEQP `rasterization.flatshading` and provoking-vertex groups.

**VK-13 · Indirect draws** (M). Expose `multiDrawIndirect`/`drawIndirectCount` on v9 (arrays already work:
valhall.c:1938-1958) so engines that have it stop issuing one call per draw; coalesce consecutive single
indirect draws under one helper. Effect: indirect-heavy engines, up to half the jobs. Blob has neither feature.
Risk: helper correctness on hardware is still unverified (first device run).

**VK-14 · MSAA stored and resolved** (M). Resolve in the tile also when the multisampled attachment is stored
(second store target or post-frame shader). Effect: engines that keep MSAA targets: one full-screen pass per
resolve. Blob behaviour unknown.

**VK-15 · Native secondaries** (L). Only matters for engines that record with secondaries; none of the three
target workloads.

**VK-16 · Measurement** (S). See section 13.

---

## 13. Measurement notes

- **Same clock.** Record `cur_freq` for every run; K is capped at 921 MHz by default, the blob is not. Compare
  at a fixed common frequency first (both pinned), then at each driver's own governor.
- **Offscreen first.** `vkmark --winsys headless -s 2240x1400` on PanVK (K) and through the wrapper on the blob
  (H): the only like-for-like Vulkan number. Note in the result whether the H device name is `Wrapper(...)`.
  The existing test script runs headless at vkmark's default size (`gpu-panfrost-test:131-136`); add the panel size.
- **On-screen.** `vkmark --winsys wayland` in a K Lomiri session, with `wayland-info` output (dmabuf main
  device) and `stat -c '%t:%T %n' /dev/dri/*` saved next to it. `MESA_VK_WSI_DEBUG=buffer` forces the copy path
  on purpose (`src/vulkan/wsi/wsi_common.c:56`, `wsi_common_drm.c:913-914`): running with and without it tells
  which path the normal run took (equal score = it was copying).
- **Batches per frame.** `strace -f -c -e trace=ioctl` over a fixed frame count, or the kernel's `drm_sched`
  tracepoints (job queued / run / done) to get job turnaround and GPU idle gaps between chains.
- **CPU per draw.** `perf record` on a draw-heavy client. Before the device: a record-only microbenchmark on
  the drm-shim (N draws with a vertex-buffer and descriptor-set rebind each, time `vkCmdDraw*` and
  `vkEndCommandBuffer`, count descriptor-pool BOs). It ranks section 1 and checks VK-02/VK-03 without the tablet.
  Not run now (builds are off limits today).
- **Blob side.** The kbase job recorder [doc: PARITY TL-01] on a vkmark run gives the blob's jobs per frame and
  per draw to set against pandecode of PanVK's chains.
- A result without the GPU frequency, the resolution, the window system and the driver identity is not comparable.

## 14. Open questions

1. In K, is Mir's linux-dmabuf main device the MediaTek card or panfrost's node? (decides VK-01)
2. Does Mir in K offer linux-dmabuf at all? Not shown by any log so far [doc: k-ui-audit].
3. Build flags of the `mesa-vulkan-panvk-v9` package (release, asserts off?). The packaging is not on the
   builder; the shared dev build is debugoptimized with asserts on (`~/src/wt/mesa-feat/build.sh:81`).
4. Does vkmark re-record its command buffers each frame or re-submit them?
5. Can the blob's Vulkan be called without the wrapper from glibc? If not, the H baseline includes the wrapper.
6. How much do job slots 0 and 1 really overlap on a 2-core G57? (upper bound of VK-07)
7. Does the JM look ahead more than one job (Suppress Prefetch rule)? [doc: `jm/panvk_cmd_jobs.h:96-106`]
8. Is the blob's instance-offset field usable with divisors? (VK-04) [doc: MV-02]
