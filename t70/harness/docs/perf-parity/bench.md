# bench: measuring mode H (blob) and mode K (Mesa) like for like in one device round

2026-12-02. Reading only: nothing was built, run, edited, committed or pushed, and the tablet was not touched.
Every statement about run-time behaviour is from source or earlier documents; "to verify on device" marks what only the tablet can settle.

Tags: **[source]** read in code today (file:line given), **[doc]** from an earlier document or device log, **[guess]** my inference.

Short names for paths (builder VM unless said otherwise):

- `PORT` = `/home/builder/ubuntu-touch-t70pro`
- `KDM` = `PORT/kleaf/kernel_device_modules-6.12`
- `K612` = `PORT/kleaf/kernel-6.12`
- `KM` = `PORT/kleaf/vendor/mediatek/kernel_modules`
- `MESA` = `/home/builder/src/wt/mesa-feat/base` (branch `panvk-v9`, `f68fa3c5aef`)
- `MIR` = `/home/builder/src/mir` (`v2.28.0-5-gbe11f39b42`), `QTMIR` = `/home/builder/src/qtmir` (`80a83c72`), `RPD` = `/home/builder/src/repowerd`
- `MANIFEST` = `/home/builder/out/rootfs/ubuntu-touch-android9plus-rootfs-arm64.tar.gz.manifest` (rootfs of 2026-12-02 11:10)
- `LISTS` = `/home/builder/.cache/t70pro/debs-chroot/var/lib/apt/lists` (the archive the rootfs is built from)
- `PROBE` = `<scratchpad>/gpu-probe-rc8.txt` (device, mode H, 2026-11-30)
- `PARITY` = `<scratchpad>/blob/PARITY-TICKETS.md`
- `DVFS` = `<scratchpad>/k-panfrost-dvfs.md`
- `UIAUDIT` = `<scratchpad>/k-ui-audit/RAW.json`
- `CPUPLAN` = `<scratchpad>/cpu-perf-plan.md`
- `<scratchpad>` is the scratchpad directory of the Mac session `cbb5138b-3f05-4c76-9992-ee878d055518` that wrote this document (under `/private/tmp/claude-501/`); a reboot or cleanup may remove it.

---

## 0. The answer in short

1. **Five workloads run unchanged on both stacks**, with the same binary and the same command line; only the session environment of the boot differs:
   `glmark2-es2-wayland --off-screen` (GLES, FBO + glFinish), a small surfaceless FBO program of our own (UI-shaped loads), `vkmark --winsys headless` (Vulkan), an off-screen Qt Quick runner (QML scenes), and a WebGL page that times an FBO loop itself. None of them waits for vsync and none goes through the compositor.
2. **Three more measure what the user sees**, vsynced, as missed frames instead of fps: the same QML scenes in a window, Lomiri's own frames during scripted transitions, and the WebGL page's animation frames.
3. `glmark2-es2-drm`, `kmscube`, `vkmark --winsys kms` and `vkcube --wsi display` are **K only** (they need the DRM card and Mesa): keep them as a K trend, not as a comparison.
4. **The two stacks do not have the same top clock today**: the blob's table tops at 1003 MHz on an MT6789, panfrost stops at 921 MHz by default. On a clock-bound load K starts 8.2 % behind before any driver difference. The round therefore has two passes: "as shipped" (what the owner gets, the pass/fail one) and "equal clock" (both pinned at 921 MHz, CPU and DRAM floors up: what the driver is worth).
5. **Nothing has to be in the image that is not a compiled program or a package**: one archive package (`glmark2-es2-wayland`), one small package of ours with three programs. The run plan, the QML scenes and the web page are text and can be sent later.
6. **Pass rule**: per workload, 5 repetitions per mode, ratio K/H with a one-sided 95 % bound; pass when the lower bound is at or above 0.98. Fail when the upper bound is below 0.98. Otherwise "not decided" and more repetitions. Frame-pacing workloads have their own rule (missed frames, and 25 % headroom over 60 fps).

---

## 1. What each stack can run

### 1.1 How a process gets its driver in each mode

- Mode H: glvnd gives EGL clients libhybris first (`10_libhybris.json`), then Mesa. On the tablet `eglinfo -p wayland` and `-p surfaceless` both answer "Android META-EGL / Mali-G57 MC2"; `-p x11` is Mesa Zink on the wrapper ICD. [doc: PROBE:132-146]
- Mode H needs the session's environment to use the blob at all: `LD_PRELOAD=/usr/lib/aarch64-linux-gnu/libtls-padding.so`, `GLIBC_TUNABLES=glibc.rtld.optional_static_tls=4096`, `HYBRIS_LD_LIBRARY_PATH=...` [doc: PROBE:10-12; source: `PORT/overlay/system/etc/environment.d/hybris-ld-path.conf:10`]. Without the preload GTK's GL aborts on the version string [doc: PROBE:162-168]. The existing probe takes these from `systemctl --user show-environment` [source: `PORT/tests/gpu-probe/device.sh:35`].
- Mode K: `t70pro-gpu-panfrost-libs` hides libhybris' EGL vendor file and the wrapper's Vulkan manifest from every process [source: `PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost-libs:4-8,51-54`]; the session gets `__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json` [source: `PORT/overlay/system/usr/share/t70pro/gfx-mode-kms.env:39`] and PanVK through `VK_DRIVER_FILES` and `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1` [source: `PORT/overlay/system/usr/share/t70pro/gfx-mode-kms-vulkan.env:13-15`].
- So one rule covers both modes: **run every benchmark with the graphics variables of the user manager of that boot** (section 2.0). The command lines are then identical.
- GLES in K comes from Ubuntu's Mesa 26.0.8-1ubuntu0.3 (`mesa-libgallium`), not from the project's Mesa tree; only PanVK is ours (`mesa-vulkan-panvk-v9 27.0.0~devel+git20261201.f68fa3c5aefd+p1`). [source: MANIFEST; `PORT/host/build-debs.sh:29-37`] A GLES fix in `MESA` changes nothing on the tablet until Mesa's GL is packaged too.

### 1.2 Table

| # | Workload | H (blob) | K (Mesa) | Unchanged on both? | Basis |
|---|---|---|---|---|---|
| W1 | `glmark2-es2-wayland --off-screen` | libhybris EGL on Wayland, GLES 2 context | Mesa panfrost on Wayland | **yes**, to verify on device | Package `glmark2-es2-wayland 2023.01+dfsg-3` is in the archive [source: LISTS, universe] but **not in the rootfs** (only `glmark2-es2-drm`, `glmark2-data`) [source: MANIFEST; `PORT/host/build-rootfs.sh:89`]. glmark2 opens `libEGL.so.1`/`libGLESv2.so.2` by name, asks for `EGL_PLATFORM_WAYLAND_KHR`, always creates a window surface, ES 2.0 context [source: glmark2 2023.01 `src/gl-state-egl.cpp`, read from upstream]. Wayland EGL clients on the blob work on the tablet (GTK 4 GL renderer with pixel read-back) [doc: PROBE:148-160]. glmark2 itself was never run in H. |
| W2 | `fbo-bench` (ours): EGL surfaceless or pbuffer, GLES 2/3 FBO | yes | yes | **yes** | Surfaceless EGL answers with the Mali renderer in H [doc: PROBE:143-146]; libhybris carries patch 0025 for it [source: `PORT/host/build-debs.sh:18-24`]. No compositor involved. |
| W3 | `vkmark --winsys headless` | wrapper ICD on the blob (Vulkan 1.3.303) | PanVK v9 | **yes**, to verify on device | `vkmark 2025.01-1build1` and `vulkan-tools` are in the rootfs [source: MANIFEST]. The wrapper ICD lists `VK_EXT_headless_surface` [doc: PROBE:35] and is built on Mesa's WSI [source: `PORT/host/build-debs.sh:551-553`]. K already runs this line [source: `PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost-test:135`]. |
| W4 | `qsg-bench` (ours): Qt 5 Quick scenes rendered off-screen with `QQuickRenderControl` | Qt 5.15 GLES on libhybris | Qt 5.15 GLES on Mesa | **yes** | `qmlbench` is **not in the archive** [source: LISTS]. Qt 5.15.18 GLES builds, QtQuick, particles, shapes, QtGraphicalEffects and the Lomiri components are in the rootfs [source: MANIFEST: `libqt5quick5-gles`, `qml-module-qtquick-particles2`, `qml-module-qtgraphicaleffects`, `qml-module-lomiri-components`]. |
| W5 | The W4 scenes in a window, vsynced (missed frames) | through Lomiri + system compositor + hwcomposer | through Lomiri on gbm-kms | yes (the display path differs by design) | Same shell binaries in both modes; only Mir's display platform differs [source: `PORT/overlay/system/usr/libexec/t70pro/gfx-mode:7-15`]. |
| W6 | Lomiri's own frames during scripted transitions | yes | yes | yes | Lomiri already logs slow frames: `[PERFORMANCE]: Last frame took 133 ms to render.` [doc: `.../scratchpad/k-round1/seat0-greeter.log:1192`]. Mir's compositor report cannot be used: qtmir does not call it (no hit for `CompositorReport`/`began_frame` under `QTMIR/src`), only Mir's own compositor does [source: `MIR/src/server/compositor/default_display_buffer_compositor.cpp:60,134,150`]. |
| W7 | WebGL page (FBO loop timed in the page, plus animation frames) | QtWebEngine 6.11 (morph-browser); the owner's Electron app | same | yes | `morph-browser-qt6`, `libqt6webenginecore6 6.11.2` in the rootfs [source: MANIFEST]. In H Chromium on Wayland has no render node and stays on software GL [doc: memory note `t70-mesa-zink-gpu-path`]; the renderer string must be recorded with the number. |
| K1 | `glmark2-es2-drm`, `kmscube`, `vkmark --winsys kms`, `vkcube --wsi display` | **no** | yes | no: K trend only | They need the DRM master and Mesa's GBM [source: `gpu-panfrost-test:6-7,120-143`]. In H Android's composer owns the display. Earlier K numbers (390 MHz): kmscube 37 fps, glmark2-es2-drm 230 [task text]. |
| - | `glmark2-es2-wayland` on screen (not off-screen) | yes | yes | yes, but it measures the compositor | Each frame ends with `wl_display_roundtrip()` [source: glmark2 2023.01 `src/native-state-wayland.cpp` `flip()`], so the score is bounded by how fast Lomiri answers. Informative only. |
| - | Mir compositor report (`--compositor-report=log`) | system compositor only (Mir 1) | nothing (qtmir draws) | **no** | [source: `MIR/src/server/report/logging/compositor_report.cpp:105-110`; see W6] |

What has never run and is the round's first risk: glmark2 on libhybris (W1), vkmark through the wrapper (W3), and whether Lomiri in K hands Mesa clients GPU buffers at all (UIAUDIT UL-10: "cannot be read from the logs"). The kit records `GL_RENDERER` / the Vulkan device name with every result and refuses a result whose renderer is llvmpipe, SwiftShader or not the expected GPU.

---

## 2. The workloads: command lines, vsync, size, record

### 2.0 Common prelude (both modes, as root)

```sh
U=phablet; X=/run/user/$(id -u $U)
# the graphics variables of this boot's user manager; H and K differ only here
senv() { sudo -u $U XDG_RUNTIME_DIR=$X systemctl --user show-environment |
  grep -E '^(LD_PRELOAD|GLIBC_TUNABLES|HYBRIS_LD_LIBRARY_PATH|WAYLAND_DISPLAY|__EGL_VENDOR_LIBRARY_FILENAMES|VK_DRIVER_FILES|PAN_I_WANT_A_BROKEN_VULKAN_DRIVER|GRID_UNIT_PX|QT_QPA_PLATFORM)='; }
# uclamp.min 40 % as repowerd gives the app in front (410/1024), then the session user
run() { uclampset -m 410 sudo -u $U env XDG_RUNTIME_DIR=$X $(senv) "$@"; }
```

- `uclampset` is in util-linux 2.41 [source: `/home/builder/.cache/t70pro/debs-chroot/usr/bin/uclampset`; MANIFEST `util-linux 2.41.3-3ubuntu2.2`].
- Why uclamp: repowerd gives Lomiri, the system compositor and "the app in front" `uclamp.min` 40 %, which moves them to the A76 cores; a program started from a shell is not the app in front and would run on the A55 cores (about a third of an A76) [source: `PORT/overlay/system/etc/deviceinfo/devices/T70Pro.yaml:51-64`]. The kit gives every benchmark the same 40 % in both modes.
- A program started from a shell connects to Lomiri as "unknown.qtmir" and is accepted [source: `QTMIR/src/modules/QtMir/Application/application_manager.cpp:676-689`].
- The phablet uid (32011 in PARITY 3.1) is read, not assumed.

### 2.1 W1: glmark2 off-screen (GLES 2)

```sh
run timeout -k 5 600 glmark2-es2-wayland --off-screen -s 2240x1400 \
    --results fps:cpu:shader --results-file $S/glmark2.csv -b :duration=5 > $S/stdout.txt 2>&1
# second size, CPU-bound side of the driver:
run timeout -k 5 600 glmark2-es2-wayland --off-screen -s 800x600 --results fps:cpu:shader \
    --results-file $S/glmark2.csv -b :duration=5 > $S/stdout.txt 2>&1
```

- Vsync: with `--off-screen` glmark2 draws into an FBO of the given size and ends each frame with `glFinish()`; no swap, no round trip to the compositor [source: glmark2 2023.01 `src/canvas-generic.cpp` `update()`: default frame end is "finish" when off-screen; `src/options.cpp`: `--off-screen`, `--frame-end`, `--results`, `--results-file`]. It also sets swap interval 0 and says so in its output when that fails ("Results may be bounded above by refresh rate") [source: `src/gl-state-egl.cpp` `valid()`].
- The Wayland window is created and configured but never gets a buffer, so nothing appears on screen [source: `src/native-state-wayland.cpp` `create_window()` waits for the configure; `visible()` is empty].
- Size: 2240x1400 is the panel; what the FBO is does not depend on the output scale. 800x600 (glmark2's default) is the small case.
- `-b :duration=5` with no scene named should run the default set with 5 s per scene [guess: from glmark2's README; check with a dry run]. About 33 scenes [guess: from memory of the default list], about 3.5 min per run.
- Record: stdout (GL_VENDOR/RENDERER/VERSION, "Surface Size", one FPS and frame time per scene, the score), the CSV, the launcher's CPU times.

### 2.2 W2: fbo-bench (ours; UI-shaped GLES loads without any window system)

```sh
run timeout -k 5 300 fbo-bench --size 2240x1400 --seconds 4 --json $S/result.json > $S/stdout.txt 2>&1
```

- A C program, linked to glvnd's `libEGL.so.1`/`libGLESv2.so.2`. Display: `EGL_PLATFORM_SURFACELESS_MESA` with a surfaceless context, else a 1x1 pbuffer, else the default display with a pbuffer; which one it got is in the result.
- GLES 2 with a few GLES 3.0 tests; nothing above 3.0, because K gives 3.1 and the blob 3.2 [doc: PARITY 1.2].
- Tests, each drawn into a 2240x1400 RGBA8 FBO for a fixed number of frames with a fixed sequence (frame index, not wall clock): `clear`, `fill-opaque`, `blend-layers` (12 full-screen translucent textured quads: what a shell composites), `text-quads` (4000 small textured quads from an atlas), `blur` (two-pass separable 13-tap, half size, as a shell's background blur), `many-draws` (2000 draw calls with a uniform change each: driver CPU cost), `texture-upload` (1024x1024 `glTexSubImage2D` per frame), `readback` (`glReadPixels` 256x256), `msaa4-resolve` (GLES 3).
- Vsync: none; every batch ends with `glFinish()` and a client-side fence wait where `EGL_KHR_fence_sync` exists.
- Record: per test frames, seconds, fps, the 1st/50th/99th percentile of frame time, user and system CPU seconds; renderer, EGL path, extensions.

### 2.3 W3: vkmark headless (Vulkan)

```sh
run timeout -k 5 600 vkmark --winsys headless -s 2240x1400 -p mailbox > $S/stdout.txt 2>&1
run vulkaninfo --summary > $S/vulkaninfo-summary.txt 2>&1
```

- H: the loader finds the wrapper ICD in its default search path; device name `Wrapper(Mali-G57 MC2)`, driver `v1.r54p1` [doc: PROBE:62]. K: the session's `VK_DRIVER_FILES` names PanVK only; outside the session `/usr/libexec/t70pro/kms-vulkan run vkmark ...` does the same [source: `PORT/overlay/system/usr/libexec/t70pro/kms-vulkan:25-39`].
- Vsync: Mesa's headless WSI offers mailbox and FIFO only, and its present does nothing but free the image [source: `MESA/src/vulkan/wsi/wsi_common_headless.c:51-54,432-446`]. `-p mailbox` is vkmark's default; "immediate" does not exist here.
- Caveat to verify on device: if the wrapper runs Mesa's WSI in its software mode, headless images are CPU-visible linear images (`MESA/src/vulkan/wsi/wsi_common_headless.c:523-540`), where PanVK uses GPU images with modifiers. No copy per frame either way, but the render target layout can differ. Run 800x600 as well: a gap that grows with the size points at the target, not the driver.
- Record: stdout (one FPS per scene, the score), `vulkaninfo --summary`.

### 2.4 W4: qsg-bench off-screen (Qt Quick scene graph)

```sh
run timeout -k 5 300 qsg-bench --offscreen --size 1280x800 --dpr 1.75 --frames 600 \
    --scene /usr/share/gpu-bench/qml/blend-layers.qml --json $S/result.json > $S/stdout.txt 2>&1
```

- A small C++ program (Qt 5.15, the version of the image): `QQuickRenderControl` renders the scene into an FBO, with an animation driver that advances exactly 16.667 ms per frame, so both modes draw the same 600 frames. `glFinish()` every frame.
- Size: 1280x800 logical at 1.75 = 2240x1400, which is what Lomiri itself renders (grid unit 14 [source: `T70Pro.yaml:12`]; "geometry 1280x800, scale 1.75" [doc: UIAUDIT, input-session, missed item 1]).
- Scenes (QML text files, can be changed after the image): `list-scroll` (Lomiri `ListItem`s flicking), `blend-layers`, `text-grid`, `blur` (QtGraphicalEffects `FastBlur` full screen), `particles`, `shell-like` (wallpaper, blur, icons with shadows).
- `QSG_INFO=1` output goes into the record: scene-graph backend, render loop, GL strings. The image carries `haliumqsgcontext` [source: MANIFEST]; if H and K use different scene-graph contexts the record shows it.
- Record: frames, seconds, fps, percentiles, CPU seconds, the QSG_INFO lines.

### 2.5 W5: the same scenes on screen (the 60 fps floor for an app)

```sh
run timeout -k 5 120 qsg-bench --window --seconds 20 --scene .../list-scroll.qml --json $S/result.json
```

- Full-screen window, vsync on, real time. The program stamps `frameSwapped` and the scene-graph phases (`beforeSynchronizing` ... `afterRendering`).
- Record: number of frames, intervals above 25 ms (1.5 refreshes) as "missed", the 50th/95th/99th percentile interval, render time per frame, window size times device pixel ratio (Qt 5 clients draw at whole scale 2 and are scaled down by the shell [doc: `.../scratchpad/display-scale/design-every-client-right.md`, table 2.1, row "기본"]; the record shows whether both modes did the same).
- This is the only client workload where the whole display path of each mode is in the number. It needs the screen on and unlocked and the window in front.

### 2.6 W6: Lomiri's own frames

- Driver of the animation, no touch needed: `lomiri-app-launch` / `lomiri-app-stop` of a small app five times (open and close animation each), from `lomiri-app-launch-tools` [source: MANIFEST]. Optional, with the owner's word before the round: synthetic swipes for the drawer, the indicators and the app spread through `/dev/uinput` with `python3-evdev` [source: MANIFEST]; the script says on the terminal what it is about to do and waits 5 s.
- Reading the frames, two ways:
  1. No code: a measurement session with `QT_LOGGING_RULES=qt.scenegraph.time.renderloop.debug=true` for Lomiri (a line in `~/.config/environment.d/`, read at the start of the user manager, so set before the boot). One line per frame with sync, render and swap times; the frame period is the difference of the line times. The existing `[PERFORMANCE]: Last frame took` lines are counted too. [doc: UIAUDIT, display-path, fix note of `frame-budget-serial-no-measurement`]
  2. Better, a kit part: frame statistics in qtmir (a ring of `frameSwapped` times per screen window, written to a file on request). The UI audit's point "the image has no frame-time measurement" is then closed for every later round.
- K only, as an addition (not a comparison): tracefs `drm:drm_vblank_event_delivered` and `gpu_scheduler:drm_run_job` during the same seconds [doc: UIAUDIT, kernel-log, verdict on KL-4]. The DSI interrupt count is not a frame counter [doc: UIAUDIT, display-path, missed item 2].
- Record: frames, missed frames, percentiles per transition; GPU busy share in the same window (3.1.4).

### 2.7 W7: WebGL (QtWebEngine now, Electron when the owner names the app)

```sh
python3 /usr/share/gpu-bench/web/serve.py --port 8377 --out $S &      # 127.0.0.1 only
sudo -u $U env XDG_RUNTIME_DIR=$X $(senv) lomiri-url-dispatcher http://127.0.0.1:8377/bench.html
```

- The page does two things and posts the result to the local server, which writes and syncs it:
  1. FBO loop: N draws of a fixed scene into a 2240x1400 framebuffer inside one callback, `gl.finish()`, `performance.now()` around it. No vsync involved and no browser flag needed. Three scenes (fill, blend, fragment-heavy).
  2. Animation: 20 s of `requestAnimationFrame` with a moderate scene; intervals above 25 ms are missed frames.
- It also posts `WEBGL_debug_renderer_info` (the page of the old probe does this [source: `PORT/tests/gpu-probe/webgl.html:8-17`]).
- Opened through the URL dispatcher the browser is a normal app in front (repowerd's uclamp applies by itself). `python3` with its standard library and `lomiri-url-dispatcher-tools` are in the rootfs [source: MANIFEST].
- Electron: the same URL in the owner's app is only possible if that app can be pointed at a URL. Otherwise a 20-line Electron main file run by the app's own Electron binary, with the flags the AppImage launcher uses (`--ozone-platform=wayland --enable-wayland-ime` [doc: memory note `t70-ut-electron-unknown-app`]), and `app.getGPUInfo('complete')` saved. Open question 8.
- Expectation to check, not a result: in H this case is probably software rendering, so K "wins" by default; the renderer string decides how to read it.

### 2.8 K1: the K-only trend (unchanged from today's test script, plus one line)

`gpu-panfrost-test` as it is [source: `gpu-panfrost-test:113-143`], plus `glmark2-es2-drm --off-screen -s 2240x1400` (the line the UI check script already uses [doc: `.../scratchpad/k-ui-audit/k-ui-device-check.sh:923-945`]). Needs the headless session (no Lomiri), so it is a different K boot from the comparison; not part of this round.

---

## 3. Equal conditions

### 3.1 GPU frequency

#### 3.1.1 The two tables

- Blob (gpufreq v2): 45 signed points, 1100 MHz ... 390 MHz [source: `KDM/drivers/gpu/mediatek/gpufreq/v2/include/gpufreq_mt6789.h:280-325`]. The working table starts at signed index 7 on an MT6789 (segment fuse 1) and at 0 on an MT6789T (fuse 2) [source: `KDM/drivers/gpu/mediatek/gpufreq/v2/gpufreq_mt6789.c:3203-3214,3320-3328`; enum at `gpufreq_mt6789.h:203-207`]. **MT6789: 38 points, top 1003 MHz (working index 0). 921 MHz is working index 6.** MT6789T: 45 points, top 1100 MHz, 921 MHz is index 13.
- panfrost: 12 points 390, 467, 545, 622, 700, 745, 790, 835, 880, 921, 962, 1003 MHz (plus 1045 and 1100 on an MT6789T) [source: `KDM/arch/arm64/boot/dts/mediatek/mt6789.dts:4047-4113`; doc: DVFS section 4]. Every one of them is a point of the blob's table too. **Default limit 921 MHz** [source: `K612/drivers/gpu/drm/panfrost/panfrost_mt6789.c:797`], module parameter `devfreq_max_mhz`, writable while running [source: `K612/drivers/gpu/drm/panfrost/panfrost_devfreq.c:20-47,49-81`]. Governor simple_ondemand, 32 ms, up at 30 % [source: `panfrost_mt6789.c:804-806`].
- Consequence: under a benchmark the blob's governor can go to 1003 MHz and panfrost to 921 MHz, a factor 1.089. To verify on device which chip grade this tablet is: `[GPU Segment] SegmentID` in `/proc/gpufreqv2/gpufreq_status`.
- No device tree in `KDM/arch/arm64/boot/dts` sets `max_gpufreq_support_off` (the switch that would also cut the table at index 7) [source: `git grep` in KDM; read at `gpufreq_mt6789.c:3510`].
- Voltages differ (the blob lowers them per chip, panfrost uses the table [doc: DVFS section 4]); that changes heat, not speed.

#### 3.1.2 Reading, mode H

| What | Where | Format | Source |
|---|---|---|---|
| Working table | `/proc/gpufreqv2/gpu_working_opp_table` (root, mode 0660) | `[06] freq:  921000, volt: ..., vsram: ...` (kHz) | `KDM/drivers/gpu/mediatek/gpufreq/v2/gpufreq_debug.c:285-296,1378-1395`; `include/gpufreq_debug.h:12` |
| Now, measured, limits, temperature | `/proc/gpufreqv2/gpufreq_status` | `[GPU OPP] Index, Freq`, `[GPU REALOPP] FmeterFreq`, `[GPU Segment] SegmentID, WorkingOPPNum`, `[PPM Ceiling]/[PPM Floor] LimitIndex, Limiter`, `Temperature` | `gpufreq_debug.c:62-170` |
| Now, cheap (for the 1 Hz sampler) | `/sys/kernel/ged/hal/current_freqency` | `index kHz` | `KDM/drivers/gpu/mediatek/ged/src/ged_hal.c:321-333` |
| Load | `/sys/kernel/ged/hal/gpu_utilization` | `loading block idle` (percent) | `ged_hal.c:349-364` |
| Load, summed (differences give an exact share) | `/sys/kernel/ged/hal/gpu_sum_loading` | `sum_loading sum_delta_time` | `ged_hal.c:123-132` |
| Time at each point | `/sys/kernel/ged/hal/opp_logs` | MHz and ms per point | `ged_hal.c:79-121` |
| Who limits | `/proc/gpufreqv2/limit_table` | one line per limiter | `gpufreq_debug.c:1334`; limiters (thermal, battery, power budget) at `KDM/drivers/gpu/mediatek/gpufreq/v2/gpuppm.c:57-96` |
| Driver side | `/sys/class/misc/mali0/device/gpuinfo`, `core_mask`, `power_policy` | | `KM/gpu/gpu_mali/mali_avalon/a16w_jm/drivers/gpu/arm/midgard/mali_kbase_core_linux.c:4225,3518,2768`; `gpuinfo` reads "Mali-G57 2 cores r0p1 0x09000903" [doc: PROBE:228] |

`gpufreq_status` refreshes the driver's debug data on every read (`gpufreq_debug.c:60`): read it at the start and end of a step, not every second.

#### 3.1.3 Reading, mode K

| What | Where | Source |
|---|---|---|
| Table, now, limits, time at each point | `/sys/class/devfreq/13000000.gpu/{available_frequencies,cur_freq,min_freq,max_freq,governor,trans_stat}` (Hz) | [doc: DVFS section 3]; `PORT/overlay/system/usr/bin/t70pro-gpu-mode:40-58` |
| Limit parameter | `/sys/module/panfrost/parameters/devfreq_max_mhz` (0 = 921 MHz) | `panfrost_devfreq.c:79-81` |
| Load | `echo 1 > /sys/bus/platform/devices/13000000.gpu/profiling`, then per client `drm-engine-fragment`, `drm-engine-vertex-tiler` (ns), `drm-curfreq-*` in `/proc/<pid>/fdinfo/<fd>` | `K612/drivers/gpu/drm/panfrost/panfrost_drv.c:553-561,692-720` |
| Safe point reached? | kernel log `MFGPLL is at ... not at the OPP's`, `the GPU clock is divided down to` | [doc: DVFS sections 2 and 3] A run after such a line is void: the GPU is at 100-230 MHz until the next boot. |

Load is not the same quantity in the two modes (GED: share of time the GPU is active; panfrost: time per job slot, and two slots can run at once). Use it to read headroom in each mode, not as a pass/fail number.

#### 3.1.4 Pinning

```sh
# H: find the index of a frequency (kHz), then floor = ceiling in GED (0 = top; a value past the table = lowest)
idx=$(awk -v f=921000 '$3+0==f {gsub(/[^0-9]/,"",$1); print $1+0; exit}' /proc/gpufreqv2/gpu_working_opp_table)
echo $idx > /sys/kernel/ged/hal/custom_boost_gpu_freq      # floor
echo $idx > /sys/kernel/ged/hal/custom_upbound_gpu_freq    # ceiling
#    release: echo 999 > .../custom_boost_gpu_freq ; echo 0 > .../custom_upbound_gpu_freq
# H, harder (debug path, switches the blob's scaling off): echo $idx > /proc/gpufreqv2/fix_target_opp_index ; release: echo -1
# K:
D=/sys/class/devfreq/13000000.gpu
echo 921000000 > $D/min_freq                               # the limit is 921 MHz already
#    release: echo 0 > $D/min_freq
# K at 1003 MHz (only after the clock-scaling check has passed above 921 MHz on this tablet):
echo 1003 > /sys/module/panfrost/parameters/devfreq_max_mhz ; echo 1003000000 > $D/min_freq
#    release: echo 0 > $D/min_freq ; echo 0 > /sys/module/panfrost/parameters/devfreq_max_mhz
```

- GED floor and ceiling: index 0 is the top, values past the table are the lowest point [source: `KDM/drivers/gpu/mediatek/ged/src/ged_dvfs.c:3579-3601,3615-3637`; `ged_hal.c:163-193,289-319`]. `perf-max` already uses the floor this way [source: `PORT/overlay/system/usr/libexec/t70pro/perf-max:20,71-75,97-98`]. The thermal and battery limiters stay above it (`gpuppm.c:57-96`), which is wanted: a throttled run shows as "frequency is not the pinned one" and is thrown away.
- The debug path fixes the point and stops scaling altogether; `-1` releases it [source: `gpufreq_debug.c:588-643`, `gpufreq_mt6789.c:879-910`]. Second choice, if GED's limits do not hold the point. To verify on device which one holds.
- The parameter is written directly, not through `t70pro-gpu-mode gpu-max`, because that command also stores the setting for later boots [source: `t70pro-gpu-mode:86-93`].
- `perf-max on` is **not** an equal condition: it puts the blob at index 0 (1003 MHz) and panfrost at its limit (921 MHz) [source: `perf-max:71-79`; doc: DVFS section 2].
- After every pin the kit reads the frequency back and writes it into the step record; a mismatch voids the step.
- GED can also switch cores off (`dcs_mode` attribute, `ged_hal.c:1518`). No DCS code in `gpufreq_mt6789.c` (no hit for "dcs") [source], so probably unused here; the kit records `dcs_mode` and kbase's `core_mask` anyway. panfrost has both cores (`shader_present=0x5` [doc: `.../scratchpad/k-round1/k-boot/dmesg-gpu-at-load.txt:43`]).

#### 3.1.5 The two passes

| Pass | H | K | Answers |
|---|---|---|---|
| A "as shipped" | default scaling (table up to 1003 MHz) | default scaling, limit as configured on the tablet (921 MHz unless the owner has set `gpu-max full`) | what the owner gets; the pass/fail pass |
| B "equal clock" | pinned at 921 MHz | pinned at 921 MHz | what the driver is worth; CPU and DRAM floors up in both (3.2, 3.3) |
| C "top", optional | pinned at index 0 | pinned at the same frequency (1003 MHz) | only when K above 921 MHz has passed its own check |

### 3.2 CPU

- Two clusters: `policy0` = CPU 0-5 (A55, 0.5-2.0 GHz), `policy6` = CPU 6-7 (A76, 0.725-2.2 GHz) [doc: CPUPLAN section 2]. Governor `sugov_ext` with 1 ms rate limits, set by `cpu-tune` in both modes [source: `PORT/overlay/system/usr/libexec/t70pro/cpu-tune:62-92`].
- Pass A: nothing changed; the benchmark gets `uclamp.min` 40 % (2.0). Pass B: additionally `scaling_min_freq = cpuinfo_max_freq` on both policies, released afterwards with 0, as `perf-max` does [source: `perf-max:64-69,94-96`].
- The firmware (MCUPM) throttles the CPU without Linux seeing it; the only window is `/sys/kernel/thermal/cpu_info` (12 numbers: minimum hints, limit frequencies, current frequencies, maximum temperatures, three each) and `is_cpu_limit` [source: `KDM/drivers/thermal/mediatek/thermal_interface.c:1089-1110,1189-1211,2326,2330`; doc: CPUPLAN 1-2]. The sampler logs both. A step with `is_cpu_limit` = 1 at any sample is void in pass B and flagged in pass A.
- Pass B needs the vendor thermal daemon up and a CPU TTJ set, the same guard `perf-max` has [source: `perf-max:38-57`]. In K the Android container runs without the GPU services [source: `PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost-android:4-24`]; whether `thermal_core` runs there is read at the start (to verify on device).
- Record per step: `time_in_state` of both policies before and after, user/system CPU seconds of the benchmark, the CPUs its threads last ran on.

### 3.3 DRAM

- The blob raises the DRAM step through `mtk_gpu_qos`; panfrost asks for nothing [doc: DVFS section 6]. Pass A leaves that as it is (it is part of what the owner gets). Pass B holds the DRAM at the top in both modes: `/sys/class/devfreq/mtk-dvfsrc-devfreq/userspace/set_freq` = highest of `available_frequencies`, release with 0 [source: `perf-max:21,81-89,102`].
- The difference between pass A and pass B in K is then the size of the missing DRAM request plus the CPU floor: a number the clock-scaling work asked for (DVFS section 6).
- Record: `cur_freq` of that devfreq device and `/sys/kernel/thermal/dram_data_rate` (`thermal_interface.c:1918-1922`) every second.

### 3.4 Heat

- Zones to log every second (type and temp of every `thermal_zone*`; these by name): `soc_max`, `cpu_little1-4`, `cpu_big1-4`, `gpu1`, `gpu2`, `soc1`, `soc2`, `ap_ntc`, `pmic6366_*` [source: `mt6789.dts:890-1168`], plus the battery's temperature, current and status from `/sys/class/power_supply/*`. `ap_ntc` may be missing (board thermistors never finish probing, UIAUDIT KL-10).
- GPU throttling starts at 85 C on `gpu2` in both modes: one trip, one cooling map for the blob (`&mali`) and one for panfrost (`&gpu`) [source: `mt6789.dts:1008-1036`]. Log `cur_state` of every cooling device; in K the one of type `devfreq-13000000.gpu` [doc: DVFS section 3].
- Gate before each repetition: wait until `gpu2` and the hottest CPU zone are at or below the temperature they had before the first repetition plus 3 C, at most 180 s; the wait and both temperatures go into the record. A repetition during which any GPU cooling state was above 0, the pinned frequency was not held, or `is_gpu_limit`/`is_cpu_limit` read 1, is void and repeated (at most twice).
- Across the two boots: boot B reads boot A's starting temperatures from the round directory and waits for the same band (plus or minus 3 C on `gpu2` and the battery) before it starts. Battery above 80 % at the start of both boots, cable in: charging current is heat, and the blob has battery limiters panfrost does not have (`gpuppm.c:78-87`).
- The owner's rule (always on external power, judged unthrottled) means a throttled sample is not a result; the round reports how long each mode could hold the load before 85 C as a separate line.

### 3.5 Background

- The Android container runs in both modes, with fewer services in K (no composer, no picture-quality service, no GPU service [source: `gpu-panfrost-android:20-24`]). That difference belongs to the modes.
- Stopped for the round in both modes, by the operator, and recorded: the Waydroid session (`waydroid session stop`; its K image is a different one), media playback, downloads. Checked and recorded, not stopped by the kit: `tailscaled` (it restarted every 9-10 s in the first K boot, UIAUDIT KL-7).
- Idle gate before each step: CPU busy share below 10 % over 5 s (from `/proc/stat`), at most 60 s of waiting; otherwise the step runs and is flagged "noisy". The ten busiest processes are written to the step record.
- Screen on and unlocked for the whole run: a display-on request to repowerd (`com.canonical.Unity.Screen.keepDisplayOn` on the system bus [source: `RPD/src/adapters/unity_screen_service.cpp:79-94,478-484`]) held by the launcher for as long as it lives. Brightness fixed at the value of boot A.
- Lomiri suspends apps that are not in front. An off-screen benchmark has no window; whether Lomiri ever stops such a process is not known [guess: no, the suspend request is made per window]. The sampler logs the process state every second; a "T" (stopped) voids the step.

### 3.6 Warm-up, repetitions, order

- One warm-up run of each workload per pass, thrown away (shader compilation, caches, first allocation of the GPU pools; Mesa's on-disk shader cache stays on, as shipped).
- 5 measured repetitions of every workload in pass A, 5 in pass B for W1 (a 10-scene subset), W2, W3, W4.
- **Round-robin, not blocks**: repetition 1 of every workload, then repetition 2 of every workload, and so on. The spread of the 5 values then contains the drift of the session (heat, memory), which is the noise the comparison has to beat.
- Reported per workload and mode: the 5 values, median, minimum, maximum, coefficient of variation. For suites (glmark2, vkmark, fbo-bench) per scene and the geometric mean.
- One boot per mode cannot show the boot-to-boot noise. Optional third boot (H again, pass B of W1 and W2 only, about 15 min): the difference between the two H boots is the real noise floor. Open question 11.

---

## 4. Records that survive a hang

- One directory for the round, on the writable partition next to the existing GPU logs: `/var/log/t70pro-gpu/bench/<round>/` with `h-<boot id>/` and `k-<boot id>/`; `/var/log/t70pro-gpu/bench/current` names the round so that boot B joins it. `/var/log/t70pro-gpu` is where the K scripts already keep their logs across boots [source: `PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost:46-50`].
- Per step its own directory `NNN-<pass>-<workload>-r<n>/` with `cmd`, `env`, `stdout.txt`, `result.json`, `sampler.csv`, `kernel.txt` (new kernel lines of the step, as `gpu-panfrost-test:79-84` does), `conditions-before.txt`, `conditions-after.txt`, `rc`.
- `PROGRESS`: one line appended **before** a step starts and one after it ends, each followed by `sync -f` on the directory (the pattern of `gpu-panfrost-test:39-40` and of PARITY 3.1). After a hang the last "start" line without an "end" line names the step that hung.
- Files are written once and never rewritten: this tablet has lost the content of files written in the 15 s before a sudden reset [doc: memory note `t70-sudden-reset-corrupts-recent-writes`]. The sampler appends and syncs its file every 5 s.
- Every step runs under `timeout -k 5 <limit>` (as `gpu-panfrost-test:80`); a step that does not end is recorded as failed and the run goes on.
- Kernel log: in K `t70pro-kms-kernel-log.service` already keeps all of it, flushed every 5 s [source: `PORT/overlay/system/usr/libexec/t70pro/kms-kernel-log:3-15`]. In H the runner starts `dmesg -w` into the round directory with the same 5 s flush (the method of `PORT/overlay/system/usr/libexec/t70pro/trace:9`).
- The run is a transient system unit (`systemd-run --unit=gpu-bench ...`), so it does not die with the adb or ssh connection; in K the USB link can drop (UIAUDIT, kernel-log, missed item 3).
- `gpu-bench run --resume` reads `PROGRESS` and continues after the last finished step. In K a hang costs the boot (the next boot is kbase again after `panfrost-once` [source: `PORT/overlay/system/usr/libexec/t70pro/gpu-mode:36-44`]); the K part is then resumed in a new `panfrost-once` boot and the record shows two boot ids.
- Size: text only, a few MB for both boots. Before pulling it to the Mac the size is said and the owner asked, as for every transfer.

---

## 5. In the image before the round, or sent later

| Thing | Where | Why there |
|---|---|---|
| `glmark2-es2-wayland` | image: one more name in `extra_packages` (`PORT/host/build-rootfs.sh:82-91`) | The system image is read-only, apt cannot install on the tablet (`build-rootfs.sh:26-27`). `glmark2-data` is already there. |
| `fbo-bench`, `qsg-bench`, the launcher (uclamp, CPU times, display-on request) | image: one package of ours, built by `host/build-debs.sh` in the same chroot as the rest | Compiled against the image's Qt and glvnd; reproducible from the repository. |
| `/usr/libexec/t70pro/gpu-bench` (runner, conditions, pinning, sampler), the comparison script | image (port overlay), **and replaceable**: `gpu-bench run --plan <file>` takes a plan from `/userdata` | Shell and Python text. A corrected plan is a few kB and can be sent after the image is on the tablet. |
| QML scenes, the web page and its server | image under `/usr/share/gpu-bench`, replaceable by path | Text. |
| Measurement switch for Lomiri's frame lines | a file in `~phablet/.config/environment.d/`, written by `gpu-bench arm` before the boot, removed by `gpu-bench disarm` | Read when the user manager starts; no image change. In K the greeter has its own environment (`kms-greeter`), not needed for the session's numbers. |
| Frame statistics in qtmir (2.6, way 2) | image (qtmir package) | Code. Not needed for the first round if way 1 is used. |
| Kernel | nothing new for H. K needs the clock-scaling kernel and device tree that are already planned for the image (DVFS section 9) | Without them K is fixed at 390 MHz and the comparison is about the clock only. |
| Permissions | all of it runs as root (the `/proc/gpufreqv2` files are 0660 root [source: `gpufreq_debug.c:1385`], uclamp needs CAP_SYS_NICE, `/dev/uinput`) and starts the programs as phablet | Same as the existing GPU scripts. |

Alternative without any image change, if the image is already fixed: build a bundle the way `PORT/tests/gpu-probe/build.sh:37-53` does (programs compiled in the 26.04 chroot, `glmark2-es2-wayland` taken out of its .deb without installing, `--data-path /usr/share/glmark2`) and put it in `/userdata/gpu-bench`. The PanVK test bundle already runs from `/userdata` (`gpu-panfrost-test:25-30`). That is a transfer of a few MB and needs the owner's word first.

Off the tablet, before the round: the runner against a fake `/sys` and `/proc` tree with stub programs (every step leaves its files; kill it anywhere and `--resume` continues), and the real programs once in the Lomiri VM on the builder (llvmpipe/lavapipe: they start, draw, write their result; the numbers mean nothing there).

---

## 6. The round, step by step

Before: image installed by sideload. Waydroid session stopped. Battery above 80 %, cable in, tablet lying open on a hard surface. `sudo /usr/libexec/t70pro/gpu-bench arm` (writes the measurement switch), then the owner restarts.

**Boot A, mode H** (default boot). `sudo systemd-run --unit=gpu-bench /usr/libexec/t70pro/gpu-bench run`:

| Step | What | Time |
|---|---|---|
| 0 | Inventory: `gfx-mode`, kernel, package versions (`dpkg-query` of mesa, libhybris, hybris-vulkan, mesa-vulkan-panvk-v9, qtmir, mir, lomiri, glmark2, vkmark), `eglinfo -B` per platform, `vulkaninfo --summary`, both OPP tables, `gpufreq_status`, `limit_table`, `dcs_mode`, `core_mask`, thermal daemon and TTJ, memory, the session's graphics variables, the plan and its checksum | 2 min |
| 1 | Idle and heat gates; starting temperatures written to the round directory | 1-3 min |
| 2 | Pass A warm-up: W1 (2240x1400), W2, W3, W4 once each, thrown away | 6 min |
| 3 | Pass A, 5 rounds of: W1 2240x1400, W2, W3, W4 (all scenes), with gates between | 5 x 7 = 35 min |
| 4 | Pass A once: W1 800x600, W3 800x600 | 5 min |
| 5 | Pass A on screen: W5 (3 scenes x 20 s x 3), W6 (launch/close x 5, swipes if agreed), W7 | 10 min |
| 6 | Pass B: pin 921 MHz, CPU and DRAM floors; warm-up; 5 rounds of W1 (10 scenes), W2, W3, W4; release everything, read back that it is released | 20 min |
| 7 | End: `opp_logs`, `time_in_state`, temperatures, kernel log, `du -sh`, `PROGRESS` "done" | 1 min |

About 80 minutes. Then `sudo t70pro-gpu-mode panfrost-once`; the owner restarts.

**Boot B, mode K**: the same command. The runner sees `kms`, reads boot A's plan, sizes, scene lists, pin frequency and starting temperatures from the round directory and refuses to start if its plan checksum differs. Step 0 additionally: `devfreq` files, `devfreq_max_mhz`, `profiling` set to 1, panfrost's kernel lines (chip grade, "frequency hopping is there"), `wayland-info` globals if the tool is there. Steps 1-7 as above. Then `gpu-bench compare` writes `REPORT.txt` in the round directory, and `gpu-bench disarm`.

The owner restarts and switches; nothing in the kit restarts the tablet.

---

## 7. Pass or fail

### 7.1 Throughput workloads (W1-W4, the FBO part of W7)

For one workload (or one scene), with the 5 values of each mode, higher is better:

- d = mean(ln K) - mean(ln H), se = sqrt(var(ln H)/5 + var(ln K)/5), t = the one-sided 95 % value for Welch's degrees of freedom (1.86 at 8).
- Lower bound L = exp(d - t se), upper bound U = exp(d + t se). Margin 2 %.
- **PASS** when L >= 0.98. **FAIL** when U < 0.98. Otherwise **NOT DECIDED**: more repetitions (the runner can add up to 4 in the same boot; for H that means the first boot must already have taken its 5).
- Next to the verdict the plain ratio of the medians and "K is ahead / level / behind" (level = 1.00 lies between L and U).

Why 2 % and why 5 repetitions: with a run-to-run spread of 1 % (what an off-screen GPU benchmark at a fixed clock usually shows [guess, measured by the round itself]) the half-width of the bound is 1.86 x sqrt(2 x 0.01^2 / 5) = 1.2 %. A K that is truly level passes in about 9 of 10 rounds, a K that is truly 3 % behind passes in fewer than 1 of 1000. If the measured spread is 3 % the half-width is 3.5 % and nothing can be decided at 2 %: the answer is then "not decided", never "pass". The margin is not widened to fit the noise; the repetitions are increased. The 2 % itself stands for what one boot per mode cannot see (boot-to-boot differences); the optional third boot (3.6) replaces that guess by a measurement.

Suites: the verdict of the suite is the rule applied to the geometric mean over its scenes, **and** no single scene may FAIL with a median ratio below 0.95. Every scene's line is in the report.

Which pass counts: **pass A** is the owner's requirement ("at least equal" as delivered). Pass B is reported beside it as "driver at equal clock". A K that passes B and fails A is short of clock, DRAM or CPU placement, not of driver; a K that fails B has driver work to do. Both statements are wanted.

### 7.2 Frame-pacing workloads (W5, W6, the animation part of W7)

- Missed frame: an interval above 25 ms (1.5 refreshes of 16.67 ms).
- **PASS** when all three hold: (a) K's share of missed frames is at most H's plus 0.5 percentage points; (b) K's share is at most 1 % in absolute terms, whatever H does (the 60 fps floor); (c) headroom: the same scene off-screen (W4) runs at 75 fps or more in pass A, that is 25 % above 60 [guess: the owner said "with headroom" without a number; open question 9].
- Reported besides: 50th/95th/99th percentile interval, and the GPU busy share during the step in each mode (3.1.3: informative).

### 7.3 Void

A step is void, repeated, and never averaged in when: the renderer is not the expected GPU; the pinned frequency was not held; a cooling state above 0 or a CPU/GPU limit flag was seen; the kernel logged a GPU fault, a job timeout or panfrost's safe point during it; the process was stopped; glmark2 said it could not set the swap interval (on-screen runs only).

---

## 8. The kit's parts

| Id | Part | Size |
|---|---|---|
| B1 | `glmark2-es2-wayland` into `extra_packages` | S |
| B2 | Runner `gpu-bench` (plan, steps, PROGRESS, resume, both modes, transient unit) | M |
| B3 | Conditions: read and pin GPU frequency in both modes, CPU and DRAM floors, 1 Hz sampler, gates | M |
| B4 | `fbo-bench` (surfaceless GLES FBO, UI-shaped tests) | M |
| B5 | `qsg-bench` and its QML scenes (off-screen and windowed) | M |
| B6 | Launcher: uclamp, CPU times, display-on request, process state | S |
| B7 | vkmark and glmark2 steps with result parsers and the renderer check | S |
| B8 | Lomiri frames: measurement switch (S) and frame statistics in qtmir (M); transition driver (app launch/close, optional uinput swipes) | M |
| B9 | WebGL page, local result server, Electron wrapper | M |
| B10 | `gpu-bench compare`: statistics, verdicts, `REPORT.txt` | S |
| B11 | Dry runs: fake `/sys` tree with stubs; one run of the real programs in the Lomiri VM | M |
| B12 | K trend: one off-screen line added to `gpu-panfrost-test` | S |

---

## 9. Open questions (most need the tablet)

1. Chip grade: MT6789 (blob top 1003 MHz) or MT6789T (1100 MHz)? `SegmentID` in `/proc/gpufreqv2/gpufreq_status`, and panfrost's kernel line.
2. Does `glmark2-es2-wayland` start on libhybris' EGL (window surface on Wayland, FBO, GLES 2)? If not, W2 carries the GLES comparison alone.
3. Does `vkmark --winsys headless` run through the wrapper ICD, and are its headless images GPU or CPU-visible ones?
4. In K, do Wayland clients get panfrost (linux-dmabuf from Lomiri) or llvmpipe?
5. Which pin holds in H: GED floor = ceiling, or the debug path? Does a pin survive the GPU powering off between runs?
6. Does `thermal_core` run and set a TTJ in K? Without it pass B (CPU floor at the top) is not started.
7. Does Lomiri stop or starve a client that has a Wayland connection but no window?
8. Which Electron app, and can it open a local URL or run a small main file with its own Electron binary? Is its GL in H software?
9. The headroom number: is 25 % over 60 fps (75 fps off-screen) what the owner means?
10. Is the pass judged at K's default limit (921 MHz) or after `gpu-max full`? With 921 MHz K starts 8.2 % behind on the clock.
11. May the round have a third boot (H again, 15 min) to measure boot-to-boot noise?
12. May the kit inject touches (uinput) for the shell transitions, announced on the terminal first?
13. Does `-b :duration=5` alone run glmark2's default set (dry run answers it)?
14. Does a uinput touchscreen reach the system compositor in H and get the right scale in K (the touch scaling fix is VM-checked only [doc: `.../scratchpad/display-scale/PLAN.md`, section "오늘 아침 K 구성의 터치 결함"])?

---

## 10. Things found on the way that others should know

- `glmark2-es2-wayland` and `qmlbench`: the first is in the archive but not in the image, the second is not in the archive at all.
- qtmir never calls Mir's compositor report, so `--compositor-report=log` says nothing about Lomiri in either mode; in H it would describe the system compositor only.
- `perf-max on` makes the two modes unequal (1003 MHz against 921 MHz).
- The blob has battery and power-budget limiters on the GPU (`gpuppm.c:78-87`); panfrost has none. A low battery throttles H only.
- The image has no `strace`, `evtest`, `libinput` tools, `wayland-info`, `curl` [source: MANIFEST; doc: `k-ui-device-check.sh:29`]; it has `python3` with the standard library, `python3-evdev`, `uclampset`, `taskset`, `wget`, `rsync`.
- coreutils in the image is the Rust one (`coreutils-from-uutils` [source: MANIFEST]); the kit's scripts use only `timeout -k`, `sync -f`, `date`, which the existing scripts already use.
