# perf-parity / compositor

Compositor-path differences between graphics mode H (blob, nested Lomiri under
lomiri-system-compositor on Android's hwcomposer) and mode K (panfrost, Lomiri's
own Mir 2.28 on gbm-kms) that cost frames or latency, independent of the GPU
driver's raw speed.

Written 2026-12-02 from source and earlier documents only. Nothing here was
measured; the tablet was not touched. Every device-dependent statement says
"to verify on device".

Claim marks: [source] read in code at the cited file:line, [doc] taken from an
earlier document, [guess] inference or recollection not read in code here.

## 0. Where the code was read

| Short | What | Revision |
|---|---|---|
| PORT | builder `~/ubuntu-touch-t70pro` | `b2792b1` |
| V1 | PORT `kleaf/kernel_device_modules-6.12/drivers/gpu/drm/mediatek/mediatek_v2/v1` | KDM `efad6df` |
| K612 | PORT `kleaf/kernel-6.12` | `65216205c` |
| MIR2 | `perf-parity/src/mir2` = canonical/mir | `393acd89` = v2.28.0 (pin `mir_rev`) |
| M2P | `perf-parity/src/mir2-packaging` (patches on MIR2) | `00e16b0` (pin) |
| QTMIR | `perf-parity/src/qtmir` | `37544621` (pin) |
| LOMIRI | `perf-parity/src/lomiri` | `7207fb6f` (pin) |
| LSC | `perf-parity/src/lomiri-system-compositor` | `5603ce2` (pin) |
| MA2 | `perf-parity/src/mir-android2-platform` | `3591d94` (pin) |
| MIR1 | canonical/mir v1.8.3 (`4da9233`, pin `mir1_rev`); `wl_surface.cpp` extracted to `perf-parity/src/mir1-wl_surface.cpp` | |
| HYB | `perf-parity/src/libhybris` | `7079712` (pin) |
| MESA | builder `~/src/wt/mesa-feat/base` | `f68fa3c` (panvk-v9). The GL Mesa in the image is the distribution's 26.0.x; same code paths assumed [guess] |

`perf-parity/src` = `<scratchpad>/perf-parity/src`
(blob-less clones, 163 MB; all reproducible from the pins in PORT `host/build-debs.sh:182-288`).
`<scratchpad>` is the scratchpad directory of the Mac session `cbb5138b-3f05-4c76-9992-ee878d055518` that wrote this document (under `/private/tmp/claude-501/`); a reboot or cleanup may remove it.

The builder's own checkouts `~/src/mir`, `~/src/qtmir`, `~/src/lomiri` are NOT at
the pinned revisions (qtmir there is `80a83c72`, pin is `37544621`), so they were
not used.

Earlier documents used: `scratchpad/kms-flip.md`, `scratchpad/kms-display-plan.md`,
`scratchpad/blob/PARITY-TICKETS.md` (1.3, 1.4, (d), (e)), `scratchpad/k-ui-audit/RAW.json`
(KL-4, UL-10, frame-budget-serial-no-measurement, missed items).

## 1. Corrections to the task statement

1. "This port forces MIR_XWAYLAND_OPTION=-shm in K" is the other way round at
   PORT HEAD. `-shm` is set in mode H only (`overlay/system/usr/share/t70pro/gfx-mode-hwc.env:17`);
   mode K sets nothing and Xwayland runs glamor + DRI3 (`gfx-mode-kms.env:40-45`),
   since commit `1c6520f` "Graphics mode K: Xwayland without -shm". deviceinfo has
   `XwaylandShm: false` (`overlay/system/etc/deviceinfo/devices/T70Pro.yaml:43`) [source].
   Which of the two the installed image has: to verify on device
   (`tr '\0' ' ' </proc/$(pidof Xwayland)/cmdline`).
2. "Cursor plane" in K: there is none. Both modes set `MIR_SERVER_CURSOR=null`
   and Lomiri draws the pointer as a QML item (section 6).
3. Mir 2 has no "frame clock" (that was libmirclient in Mir 1). Pacing in Mir 2 is
   only: the display platform's `post()` and Wayland frame callbacks.

## 2. The two pipelines, stage by stage

### 2.1 Mode K

```
libinput (mir:evdev-input) -> Mir input -> qtmir -> Qt GUI thread (QML)
Qt threaded render loop (QSGRenderThread) in Lomiri:
  sync -> render (Mesa panfrost, GLES) straight into the GBM scan-out surface
  eglSwapBuffers + gbm_surface_lock_front_buffer        (MIR2 buffer_allocator.cpp:291-298)
  drmModePageFlip(EVENT)                                 (MIR2 kms_page_flipper.cpp:79-81)
     kernel: wait for the GPU fence INSIDE the ioctl     (V1 mtk_drm_drv.c:2439-2446)
     kernel: synchronous commit, GCE packet queued       (V1 mtk_drm_drv.c:2520, 2568)
  wait for the flip event (select, no timeout)           (MIR2 display_buffer.cpp:250-251, kms_page_flipper.cpp:129)
     event sent from the GCE callback at "frame done"    [doc kms-flip.md 2, 4]
OVL0_2L layer 0 (XRGB8888 linear dumb buffer) -> DSI
```

- One full-screen pass per frame: Qt's. qtmir makes Mir's output surface current
  and Qt draws into framebuffer 0 of it (QTMIR `platformscreen.cpp:597-633`,
  MIR2 `buffer_allocator.cpp:275-281`) [source]. Mir's own compositor/renderer is
  not in the path (QTMIR `qtcompositor.cpp:19-31` only starts and stops Qt's).
- No CPU copy, PROVIDED the GBM output surface is used. That needs the rendering
  platform bound to the display card:
  - mediatek has no render node (`.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC`,
    V1 `mtk_drm_drv.c:11294-11295`) [source], so Mir's render probe takes card0
    itself (MIR2 `platform_symbols.cpp:419-432`), GBM on it is Mesa's kmsro -> panfrost
    (driver name "mediatek") [doc kms-display-plan 2.2, 2.3], and panfrost's renderD
    node is probed as a second device (`platform_symbols.cpp:357-361, 434-467`).
  - Mir loads a rendering platform for EVERY supported device
    (MIR2 `platform_probe.cpp:166-198`, `default_configuration.cpp:264-317`;
    `MIR_SERVER_PLATFORM_RENDERING_LIBS` is not set in K, `gfx-mode-kms.env`) [source].
    So K has two gbm-kms rendering platforms, two EGL displays.
  - qtmir picks per sink the provider with the best `suitability_for_display`
    (QTMIR `screensmodel.cpp:225-245`); the card0 platform shares the display's GBM
    device (MIR2 `platform.cpp:133-150`) and answers `best`
    (`buffer_allocator.cpp:498-510`); the panfrost-node platform answers only
    `supported` through CPU buffers (`:512-516`). The card0 one wins, and
    `surface_for_sink` gives a `GBMOutputSurface` (`:521-540`) [source].
  - If that selection ever went the other way the output would be
    `CPUCopyOutputSurface` (`:542-548`): a full-screen read-back and CPU copy per
    frame. By source it does not; to verify on device (section 9, check V3).
- Scan-out buffer: XRGB8888 (`buffer_allocator.cpp:537`), GBM surface
  RENDERING|SCANOUT with the plane's modifier list, framebuffer added WITHOUT
  modifiers (`drmModeAddFB2(..., 0)`, MIR2 `gbm_display_allocator.cpp:81-82, 118-143`)
  [source]. The driver registers no modifier list, so linear only
  [doc kms-display-plan 2.2]; the buffer is a card0 dumb buffer
  (`dma_alloc_attrs`, `DMA_ATTR_WRITE_COMBINE`, V1 `mtk_drm_gem.c:144, 188, 240`)
  imported into panfrost by kmsro [doc 2.3].
- Flip: legacy `drmModePageFlip` through the atomic helper [doc kms-display-plan 2.2];
  no async flip (`DRM_CAP_ASYNC_PAGE_FLIP` 0) [doc kms-flip 3]; one 60 Hz mode,
  vtotal 1670 of which 270 lines (2.69 ms) blanking [doc RAW.json KL-4 verdict].

### 2.2 Mode H

```
LSC (Mir 1.8.3, evdev) -> wl_seat -> Lomiri's Mir 2 (mir:wayland) -> qtmir -> Qt GUI thread
Qt threaded render loop in Lomiri:
  sync -> render (blob through libhybris) into the host EGL window (gralloc buffer)
  eglSwapBuffers:
     blob queueBuffer(fence) -> libhybris sync_wait(fence)   = wait for the GPU   (HYB wayland_window.cpp:262-267)
     wl_surface.attach/commit to LSC (android_wlegl buffer)                        (HYB wayland_window.cpp:178-230)
  wait for LSC's frame callback for this commit, at most 100 ms                    (MIR2 displayclient.cpp:326-388)
LSC compositor thread:
  GL pass: Lomiri's buffer drawn full-screen into the HWC client target           (MA2 commit 15820f5; real_hwc2_wrapper.cpp:144-161, 351-405)
     (consuming the buffer is what sends Lomiri its frame callback)                (MIR1 wl_surface.cpp:334-371)
  set_client_target + validate + present                                          (MA2 real_hwc2_wrapper.cpp:388-400)
  wait for the PREVIOUS frame's present fence                                      (MA2 real_hwc2_wrapper.cpp:414-421)
Android composer (MTK HWC blob) -> mediatek DRM (same commit path, HWC flavour) -> OVL -> DSI
```

- Two full-screen passes per frame: Qt's, then LSC's GL pass. HWC2 device
  composition (overlay planes) is OFF by default in this port; it turns on only
  with the file `/var/lib/lomiri-system-compositor/hwc2-device-composition`,
  the deviceinfo key or the environment variable (MA2 commit `15820f5`,
  `hwc2_display_composition.cpp` `choose_hwc2_device_composition`,
  `real_hwc2_wrapper.cpp:144-161`: log line "off, composing every frame with GL
  as before") [source]. deviceinfo has no such key (PORT `T70Pro.yaml`) [source].
- Lomiri's Mir 2 turns the blob's own swap throttling off
  (`eglSwapInterval(dpy, 0)`, MIR2 `wl_egl_display_provider.cpp:66-67`) and paces
  on the host's frame callback instead [source].
- LSC's stream for a Wayland client allows frame dropping
  (MIR1 `wl_surface.cpp:98`) [source]; it does not matter here because Lomiri
  waits for each frame to be consumed.
- Two `validate` round trips to the Android composer per frame (prepare, and
  again in set: "FIXME ... Validate here too", MA2 `real_hwc2_wrapper.cpp:394-398`) [source].

### 2.3 The same in both modes

- Same QPA plugin (`QT_QPA_PLATFORM=mirserver`, LOMIRI `data/systemd-user/lomiri-systemd-wrapper.in:43`).
  It reports `ThreadedOpenGL` and `BufferQueueingOpenGL`
  (QTMIR `qpa/mirserverintegration.cpp:93-104`), so Qt chooses the threaded render
  loop in both modes unless `QSG_RENDER_LOOP` overrides it [source]. The port sets
  no `QSG_*` variable (git grep over PORT overlay and host: none) [source]; what the
  session packages set: to verify on device (`/proc/$(pidof lomiri)/environ`).
- `QML_NO_TOUCH_COMPRESSION=1` in both (LOMIRI `lomiri-systemd-wrapper.in:10`,
  `data/lomiri-greeter-wrapper:22`) [source].
- Client frame callbacks: a client's commit makes qtmir schedule a scene update
  (QTMIR `mirsurfaceitem.cpp:1054`); the buffer is consumed, and the client's frame
  callback sent, when Qt's next frame takes it during sync
  (QTMIR `mirsurface.cpp:496-557`; MIR2 `linux_dmabuf.cpp:1151-1167`) [source].
- No damage, no buffer age, anywhere: Mir's output surface calls plain
  `eglSwapBuffers` (MIR2 `buffer_allocator.cpp:291-298`), neither MIR2 platforms nor
  QTMIR contain `eglSwapBuffersWithDamage`, `EGL_BUFFER_AGE` or partial-update
  calls (grep: none) [source], libhybris posts full damage when given none
  (HYB `wayland_window.cpp:204-218`) [source], and Qt 5's GL scene-graph renderer
  redraws the whole window for any change [guess: Qt 5.15 behaviour, not read here].
  So every changed frame repaints 2240x1400 in both modes; only driver-side tile
  elimination can save work (MESA has it on by default for 2D render targets:
  `pan_resource.c:790-806`, debug flag `nocrc` `pan_screen.c:55`; whether the
  image's Mesa applies it to the kmsro scan-out buffer is the GLES agent's question).
- SHM client buffers are uploaded whole with `glTexImage2D` on every new buffer,
  in Qt's render thread (MIR2 `shm_buffer.cpp:152-202`) [source].
- The pointer is a QML item in both (section 6).

## 3. Vsync waits and pipeline depth

### 3.1 K: one stage, double-buffered, hard deadline

`DisplaySink::post()` (MIR2 `display_buffer.cpp:178-270`) [source]:
1. waits for a still-pending flip (`:186`),
2. schedules this frame's flip (`:204`),
3. with one output, waits for that flip at once (`:250-251`, comment "making us
   double-buffered"). `holding_client_buffers` is never set (only its declaration,
   `display_sink.h:89`), so this branch is always taken [source].

Qt's render thread is therefore blocked in `swapBuffers()` until the frame-done
of the refresh in which its frame was latched. The next frame's sync starts
only then. Inside one refresh (16.67 ms) the render thread must do, in series:

```
sync + scene-graph render (CPU, Mesa)  ->  GPU jobs (waited for in the flip ioctl)
  ->  mtk_atomic_commit (CPU, synchronous)  ->  GCE packet queued before the next frame-done
```

[source for each step: section 2.1; doc kms-flip.md 1-2 for the GCE side].

Consequences:
- A frame whose chain takes 16.7 < T < 33.3 ms is shown for two refreshes, and so
  is every following one: a steady 18 ms frame gives 30 fps, not 55. This is the
  classic double-buffer cliff. The one K measurement fits: kmscube (same loop:
  render, flip, wait for the event) ran at 37 fps = 1.63 refreshes per frame at
  390 MHz [doc kms-flip.md 1].
- Latency is the best possible: frame start to start of scan-out = 1 refresh.
- The split of the 16.67 ms between Qt CPU, GPU and commit CPU is unknown
  [doc RAW.json KL-4 and frame-budget-serial-no-measurement: both "uncertain"].

### 3.2 H: three stages, queued, soft deadline

Lomiri's render thread is also serial for its own CPU and GPU (libhybris waits
for the fence, HYB `wayland_window.cpp:262-267`) [source], but it is released by
LSC consuming the buffer, not by the display, and LSC itself runs ahead of the
display by one frame (it waits for the present fence of the frame BEFORE the one
it just presented, MA2 `real_hwc2_wrapper.cpp:414-421`) [source].

Steady state with Lomiri producing every refresh (worked example: Lomiri 8 ms
per frame, LSC pass 2 ms; vsyncs at 0, 16.7, 33.3 ...):

| Event | Time (ms) |
|---|---|
| LSC consumes frame n, Lomiri released to draw n+1 | 16.7 |
| Lomiri commits n+1 | 24.7 |
| LSC blocked on present fence of n-1 until | 33.3 |
| LSC consumes n+1, presents it (n still queued in HWC) | 33.3 - 35.3 |
| n+1 on screen | 66.7 |

Frame start to start of scan-out is about 3 refreshes (50 ms) in H against 1
(16.7 ms) in K. The code gives the two queue points [source]; that the MTK
composer shows one presented frame per vsync in order is an assumption about a
blob [guess]. To verify on device (section 9, V6).

Consequences:
- A slow Lomiri frame in H costs one repeated frame and then the queue absorbs it:
  18 ms frames give about 55 fps with judder, not 30.
- H pays for that with about two refreshes more latency on everything, pointer
  and touch included. This is the most likely reason the mouse pointer "felt
  smoother" in K at the same or even lower frame rate (the pointer is drawn the
  same way in both modes, section 6) [guess].

### 3.3 Whether a client frame can miss a vblank because of pipeline depth

- K: client commit -> next Lomiri frame start (0..1 refresh wait, 0 if Lomiri was
  idle) -> 1 refresh to scan-out. A client frame is late by a whole refresh only
  if Lomiri's own chain misses (3.1) or if Lomiri's GPU job has to wait for the
  client's unfinished job (section 4).
- H: the same first hop, then the 2 extra refreshes of 3.2.

## 4. K only: a client's unfinished GPU work stalls the shell (implicit sync)

- Mesa's Wayland EGL flushes, waits only for the PREVIOUS frame's throttle
  callback, and commits; nothing waits for the current frame's GPU work
  (MESA `src/egl/drivers/dri2/platform_wayland.c:1847, 1884-1887, 1967`) [source,
  in the panvk-v9 tree; the image's Mesa 26.0.x assumed the same].
- panfrost makes every job wait for all fences of every buffer it touches and adds
  its own fence to them as a WRITE fence, sampled textures included
  (K612 `drivers/gpu/drm/panfrost/panfrost_job.c:273, 289`) [source].
- So when Qt's frame samples a client buffer whose rendering is still running,
  Lomiri's job queues behind the client's job, and the flip ioctl waits for
  Lomiri's job (V1 `mtk_drm_drv.c:2439-2446`). With 3.1 that is a missed refresh
  for the whole screen: shell animations, pointer, every other window.
- Mir can avoid this only with explicit sync: it holds a commit back until the
  acquire point signals (MIR2 `frontend_wayland/wl_surface.cpp:654-740`), but the
  protocol is offered only if a rendering device has `DRM_CAP_SYNCOBJ_TIMELINE`
  (MIR2 `gbm-kms/server/kms/platform.cpp:448-463`,
  `frontend_wayland/wayland_connector.cpp:395-396`). panfrost has
  `DRIVER_SYNCOBJ` without the timeline flag (K612 `panfrost_drv.c:589`) and
  mediatek has neither (V1 `mtk_drm_drv.c:11294-11295`) [source]. So in K no
  client can use explicit sync, and Mir has no wait for implicit fences
  (grep for `POLLIN`, `EXPORT_SYNC_FILE` in MIR2 `linux_dmabuf.cpp`, `wl_surface.cpp`: none) [source].
- H does not have the problem: the client's `eglSwapBuffers` waits for its own
  fence before it commits (HYB `wayland_window.cpp:262-267`) [source]. A slow app
  slows only itself.

Size: nothing for the shell alone; for a GPU-heavy client (game, Waydroid,
browser canvas, glmark2 in a window) the shell's frame time becomes at least the
client's GPU time. To verify on device (V5).

## 5. Planes: direct scan-out, overlays, video

| | H | K (pinned) |
|---|---|---|
| Shell frame | HWC client target, one layer [source MA2 15820f5] | plane 0, one layer |
| Full-screen app | composed by Qt, then by LSC (3 full-screen passes counting the app's own) | composed by Qt (2 passes) |
| Overlay planes for client buffers | only with the toggle file: HWC2 device composition + client buffer pass-through as subsurfaces (M2P patches 4001-4003, MA2 `96c9cc9`, `3591d94`) [source patch headers] | none. Mir's gbm-kms bypass is dead in 2.28 (`holding_client_buffers` never set; `NullFramebufferProvider`, "TODO ... so bypass/overlays can work again", MIR2 `buffer_allocator.cpp:595-606`) and qtmir never calls Mir's `overlay()` with client buffers [source] |
| Usable hardware layers without HWC | 6 (HWC layering) [doc] | 2: only planes below `mtk_atomic_plain_layer_nr()` pass the check (V1 `mtk_drm_drv.c:1930-1979`) [source]; OVL0 (4 layers) is ticket KD-06 [doc] |
| Plane formats | XRGB/ARGB8888, RGB565, YUYV family, NV12/NV21, P010 ... (V1 `mtk_drm_plane.c:31-42`) [source]; generic clients: one-plane RGB or YUYV only, no scaling [doc PARITY 1.3] | same driver |
| Hardware video decode to the screen | droidmedia + hybris EGL image, sampled as external texture without copy (M2P 4005, QTMIR `21983c65`) [source patch header] | not in the pinned image: media-hub and port `kms-video` branches are unpushed [doc PARITY 1.4]. Protected video on a plane needs `mir:atomic-kms` and the unpinned branches `t70pro-kms-l1` / `t70pro-kms-video` [doc PARITY MQ-01, MQ-02] |

Neither mode uses a plane for ordinary content today. For the shell's frame
rate this is neutral; for full-screen video and games both modes pay Qt's
full-screen pass, and H pays LSC's on top.

## 6. Cursor

- Both modes: `MIR_SERVER_CURSOR=null`. Lomiri sets it itself whenever
  `MIR_SERVER_HOST_SOCKET` is unset (LOMIRI `src/main.cpp:40-44`), and the session
  wrapper unsets that variable in both modes (`lomiri-systemd-wrapper.in:28`);
  K also states it (`gfx-mode-kms.env:20`) [source]. LSC's own cursor is off by
  default (`enable-hardware-cursor` false -> `NullCursorListener`,
  LSC `src/server.cpp:167-183`, `src/server.h:107-109`) [source].
- So every pointer movement is a full Qt frame in both modes: the whole scene at
  2240x1400, then (H) LSC's pass.
- K kernel: the DRM core's cursor plane is plane 14, which the generic-KMS check
  rejects (V1 `mtk_drm_drv.c:1961-1979`; `OVL_LAYER_NR 15`, `mtk_drm_crtc.h:42`)
  [source]; Mir's gbm-kms cursor uses the legacy cursor ioctl
  (MIR2 `real_kms_output.cpp:260-294`), which goes to that plane [doc kms-display-plan 4.2].
  Plane 1 (OVL0_2L layer 1) is the only spare layer.
- Why K felt smoother: 1 refresh of pipeline instead of about 3 (section 3) [guess].

## 7. Buffers between clients and the compositor

### 7.1 K
- linux-dmabuf: enabled when the EGL display has the import-modifiers extension
  (MIR2 `gbm-kms/server/buffer_allocator.cpp:140-158`); formats and modifiers are
  whatever EGL reports (`linux_dmabuf.cpp:112-170`) [source]. panfrost prefers
  AFBC 16x16 sparse (+YTR) for renderable shared buffers
  (MESA `pan_resource.c:538-546, 774-787`) [source], so client window buffers
  should arrive as AFBC [guess until seen on device].
- Feedback main device: Mir takes `EGL_DRM_DEVICE_FILE_EXT` of its EGL display
  (MIR2 `linux_dmabuf.cpp:1442-1464`, sent at `:922-925`). For a kmsro display Mesa
  sets the EGL device to the compatible render-only device, panfrost
  (MESA `egl_dri2.c` `dri2_setup_device`: `dri_query_compatible_render_only_device_fd`),
  so clients find panfrost's render node (`loader.c:321-338`,
  `platform_wayland.c:2197-2218`) [source]. If that lookup failed, Mesa falls back
  to `wl_drm` (`platform_wayland.c:2709-2726`) [source], and if that failed too the
  client would render with llvmpipe into SHM. By source it works; the logs of the
  first K boot could not show it [doc RAW.json UL-10, "uncertain", rated major].
  To verify on device (V4).
- Import: one EGLImage per dma-buf, bound as a texture, no copy
  (MIR2 `linux_dmabuf.cpp:1541-1550`; QTMIR `mirsurface.cpp:536-545`) [source].
- Xwayland: glamor + DRI3 on Mesa, buffers by dma-buf (section 1) [source env].
- Scan-out: linear only. The OVL can read AFBC but only 32x8 blocks with a
  1024-byte body alignment, panfrost writes 16x16 with 128-byte alignment
  [doc kms-display-plan 4.5]. Per frame the GPU writes 12.5 MB and the OVL reads
  12.5 MB (2240 x 1400 x 4).

### 7.2 H
- `android_wlegl` buffers from libhybris clients, imported through
  `EGL_WL_bind_wayland_display` as EGL images bound to a texture, no copy
  (MIR2 `src/platform/graphics/egl_wayland_allocator.cpp:145-153`) [source].
  External (YUV) images: sampled directly since M2P 4005 + QTMIR `21983c65`
  [source patch headers].
- Xwayland runs with `-shm`: no glamor, every X11 client draws with llvmpipe
  (PORT `T70Pro.yaml:36-43` comment) and each frame of each X11 window is a
  whole-surface `glTexImage2D` in Lomiri's render thread
  (MIR2 `shm_buffer.cpp:152-202`) [source]. A maximised X11 window is 12.5 MB
  per frame through the CPU twice (llvmpipe draw, upload).
- Whether the blob's gralloc gives AFBC buffers to Lomiri's window and to the HWC
  client target is not readable from here; to verify on device.

## 8. Input to photon

| Step | H | K |
|---|---|---|
| Kernel event -> compositor | LSC (Mir 1 evdev) | Lomiri's Mir 2 (`mir:evdev-input`, `gfx-mode-kms.env:16`) |
| Hop to the shell | wl_seat to nested Lomiri (process hop) | none |
| Qt | same qtmir feeder, no touch compression | same |
| Frame start -> scan-out start | about 3 refreshes (3.2) | 1 refresh (3.1) |

No input resampling or prediction was found in either path (not searched
exhaustively) [guess]. Rough averages, touch sensor excluded: wait for the next
frame start (8 ms) + pipeline + half a scan-out (8 ms) = about 33 ms in K and
about 66 ms in H [guess from 3.1/3.2; to verify on device].

## 9. Ranking (by expected effect on UI frame rate, then latency)

| # | Difference | Who loses | Effect |
|---|---|---|---|
| 1 | K waits for each flip before starting the next frame; the whole CPU+GPU+commit chain has a hard one-refresh deadline (3.1) | K | 60 -> 30 fps as soon as the chain exceeds 16.67 ms; H degrades to 1000/T. Largest structural risk to the 60 fps floor |
| 2 | K: the flip ioctl waits for the GPU, so CPU of frame n+1 cannot overlap GPU of frame n (2.1) | K (H is serial too, but see 1) | Budget is CPU + GPU + commit instead of max(CPU, GPU + commit). Headroom item |
| 3 | K: implicit sync couples the shell to clients' GPU time (4) | K | Shell drops frames whenever a client is GPU-heavy; none for the shell alone |
| 4 | H: LSC's extra full-screen GL pass and two composer validates per frame (2.2) | H | K saves one 3.1 Mpx pass per frame; H baseline numbers depend on the toggle file |
| 5 | Pipeline latency: about 3 refreshes in H, 1 in K (3.2) | H | About 33 ms more input-to-photon in H; explains the pointer |
| 6 | Xwayland: `-shm` + llvmpipe + whole-surface uploads in H, glamor + dma-buf in K (7) | H | X11 apps: K far ahead (if the image matches PORT HEAD) |
| 7 | K: no compositor GPU priority; panfrost uAPI 1.2 has none (K612 `panfrost_drv.c:599-600`), Mir asks for none (MIR2 `buffer_allocator.cpp:452-455`) | K | Unknown; only with GPU-heavy clients. kbase can prioritise, whether H's stack asks for it was not read [guess] |
| 8 | Scan-out and client buffer formats: linear scan-out in K (7.1); H unknown | K? | Memory bandwidth only; unknown until H is read on device |
| 9 | Overlay planes / direct scan-out: unused in both by default (5) | neither | Video and full-screen games only |
| 10 | Cursor plane: none in both (6) | neither | Pointer movement costs a full frame in both |
| 11 | Damage / buffer age: unused in both (2.3) | neither | Whole-screen repaint in both; driver tile elimination decides |
| 12 | Render loop and Qt environment: identical (2.3) | neither | None by source; verify the environment once |

## 10. Proposed work items

### C-01 Adaptive flip wait in Mir gbm-kms (rank 1)
- What: in `DisplaySink::post()` keep today's immediate wait when the flip was
  scheduled in time, and skip it when the flip was scheduled too late to make the
  coming frame-done (time since the last flip's timestamp greater than the
  refresh period minus a margin). The wait then happens at the start of the next
  `post()` (`:186`), as the code's own first comment describes. On-time frames
  keep 1 refresh of latency; late frames no longer halve the rate.
- Where: MIR2 `src/platforms/gbm-kms/server/kms/display_buffer.cpp:178-270` as a
  new mir2-packaging patch; the flip timestamp is already returned by
  `KMSPageFlipper::wait_for_flip` (`kms_page_flipper.cpp:89-160, 175-186`).
- Needs 3 scan-out buffers; Mesa's GBM surface has 4 (MESA `egl_dri2.h:355`,
  `platform_drm.c:88-100`) and Mir checks for a free one before rendering
  (`buffer_allocator.cpp:267-273`) [source].
- Effect: frames with 16.7 < T < 33.3 ms: 30 fps -> about 1000/T fps (18 ms -> 55).
  No change when T < 16.7 ms. Basis: structure [source] + kmscube 37 fps [doc].
- Risk: one refresh more latency while frames are late; never a second pending
  flip (the kernel answers `-EBUSY`, V1 `mtk_drm_drv.c:2342-2356`), which the
  wait at `:186` already prevents.
- Before the device: write the patch and a unit test against Mir's KMS mocks; run
  Lomiri in the QEMU K test (`k-vmtest`) for correctness. Speed only on the tablet.

### C-02 Flip from a helper thread, so Qt's CPU overlaps the GPU (rank 2)
- What: `post()` hands the framebuffer to a flipper thread that calls
  `drmModePageFlip` (which blocks for the GPU fence in this kernel) and returns to
  Qt; the next `post()` waits for that thread and for the flip. Engage only when
  frames are late (same test as C-01).
- Alternative in the kernel: make the generic-KMS commit wait for fences in a
  worker. The driver has the non-blocking path compiled out with a race warning
  (V1 `mtk_drm_drv.c:2553-2560`) [source], so the user-space thread is the safer place.
- Effect: frame time becomes max(Qt CPU, GPU + commit) instead of their sum;
  size unknown until the split is measured (V1, V2).
- Risk: uses 3 of Mesa's 4 buffers at peak; one more refresh of latency while engaged.
- Before the device: after C-01, same test bed.

### C-03 Hold a client buffer back until its rendering is done (rank 3)
- What: in `WlSurface::commit()`, when a dma-buf is attached without an explicit
  acquire point, poll the dma-buf fd for readability and apply the commit when it
  signals, reusing the pending-buffer machinery that exists for explicit sync
  (MIR2 `wl_surface.cpp:654-740`). The previous buffer stays on screen meanwhile.
- Alternative: `DRIVER_SYNCOBJ_TIMELINE` on panfrost so that Mir offers
  linux-drm-syncobj-v1; then Mir must import the syncobj on the panfrost fd, not
  on card0 (`buffer_allocator.cpp:551-563` uses the provider's own fd).
- Effect: with a GPU-heavy client the shell stays at its own rate; today it is
  bounded by the client's GPU time. None for the shell alone.
- Risk: a client that never finishes keeps its old picture; needs a timeout.
- Before the device: patch + Mir unit test; VM with virtio-gpu shows the protocol
  side only.

### C-04 Compositor GPU priority (rank 7)
- What: bring the panfrost uAPI backport (1.6, already a branch [doc PARITY 1.4,
  KP-01]) into the image and request `EGL_IMG_context_priority` HIGH for Mir's
  output context (MIR2 `buffer_allocator.cpp:452-457`).
- Effect: unknown; GPU-heavy clients only. Job Manager jobs are not preempted
  mid-job, so the gain is bounded by the client's longest job.

### C-05 Record what H really does before calling anything "parity" (ranks 4, 5, 6, 8)
- What: no code. The H baseline must record: the device-composition toggle
  (present or not), Xwayland's command line, and the three stage times of 3.2.
  Without them an H number cannot be compared with a K number.

### C-06 Pointer on plane 1 (rank 10), C-07 direct scan-out for full-screen video (rank 9)
- Later; neither is a parity item (H has neither). C-06 needs Mir's atomic-kms
  with explicit plane choice or a kernel change that offers layer 1 as the cursor
  plane, plus a path from Lomiri's QML cursor to Mir's cursor image. C-07 is the
  generalisation of the protected-video work (`t70pro-kms-l1`, `t70pro-kms-video`).

### C-08 AFBC scan-out (rank 8)
- Already described as F5 in kms-display-plan 4.5; needs the kernel to announce
  the modifier and compute the body offset, Mir to pass modifiers to AddFB2
  (`gbm_display_allocator.cpp:81-82` passes none) and panfrost to render 32x8.
  Only worth it if V7 shows a bandwidth limit.

## 11. Device checks (one K boot, one H boot)

| # | Check | Reads |
|---|---|---|
| V1 | K, 10 s of continuous shell animation with `QSG_RENDER_TIMING=1` in Lomiri's environment | sync / render / swap per frame: the CPU share and the frame period (16.7 or 33.3) |
| V2 | K, `strace -T -e trace=ioctl -p <QSGRenderThread tid>` for 3 s | `DRM_IOCTL_MODE_PAGE_FLIP` count per second = real frame rate; time in each call = GPU wait + commit |
| V3 | K, Mir's informational lines of greeter and session (send the greeter's stdout to the log first, [doc RAW.json greeter-mir-info-log-lost]) | "Selected rendering driver ... for device" twice, "Enabled linux-dmabuf import support"; and in V2 no dumb-buffer mapping per frame (GBM surface, not CPU copy) |
| V4 | K, `WAYLAND_DEBUG=1` on one Qt app and one GTK app; `ls -l /proc/<pid>/fd` | `zwp_linux_dmabuf` buffers with an AFBC modifier; the app holds panfrost's render node, not llvmpipe |
| V5 | K, a GPU-heavy window (glmark2-es2-wayland) while dragging another window | shell flip count per second with and without the heavy client (section 4) |
| V6 | Both modes, pointer or touch latency: 240 fps phone video of a dragged window against the finger, or evdev timestamp against the flip event (K) and the present fence (H) | the 1 against 3 refreshes of section 3 |
| V7 | H, once: is the toggle file there; `cmdline` of Xwayland; mediatek debugfs layer dump for the client target's format and compression | C-05 |
| V8 | K: `scratchpad/kms-flip-check.sh` (modetest flip rate without GPU, kmscube, kmscube -A) | whether the display path alone holds 60 Hz [doc kms-flip.md 8] |

The DSI interrupt count is not a frame counter (60 per second at 30 fps too)
[doc RAW.json display-path missed item 2]; use V1/V2.

## 12. Open questions

1. How the 16.67 ms of a K shell frame split into Qt CPU, GPU and
   `mtk_atomic_commit` CPU. Decides whether C-01 alone reaches the floor.
2. Whether the MTK composer blob really shows one presented frame per vsync
   (the "3 refreshes" of H).
3. Whether H's gralloc uses AFBC for Lomiri's window and the client target.
4. Which Xwayland option the installed image has (PORT HEAD or older).
5. Whether the session packages set `QSG_RENDER_LOOP` or other `QSG_*` variables.
6. Whether the image's Mesa (26.0.x) keeps tile elimination on for the kmsro
   scan-out buffer (GLES agent).
7. Whether the image's Mesa (26.0.x) has the same Wayland swap path as the
   panvk-v9 tree read for section 4 (flush, throttle on the previous frame, commit).
8. Why kmscube reached only 37 fps at 390 MHz with a trivial scene: GPU time,
   commit CPU time or a missed frame-done in the GCE path (V8 separates them).
