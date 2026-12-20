# PanVK and panfrost GL device tests for the T70 Pro (first hardware round)

Offline bundle: copy this folder to the tablet (USB, adb, SD — it needs no
network there) and run one script. It contains the tests, not the system
driver; the PanVK build to test is given as an ICD json, and a GL build
(the panfrost gallium driver) is found next to it in `gl/`. A few builds
from the builder can be shipped inside `drivers/` (see below).

Built on the builder (Ubuntu 26.04.1 arm64, glibc 2.43-2ubuntu2.7,
libstdc++ 16), the same release as the tablet's rootfs (manifest of
2026-12-01: glibc 2.43-2ubuntu2.7, libstdc++6 16-20260322, libdrm 2.4.131),
so the binaries run there as they are.

**Nothing in here has run on the tablet yet.** On the builder the tools were
only run against the panfrost drm-shim, which does not execute GPU work.

Before running: the tablet must be booted in its panfrost GPU configuration
(the port's GPU mode switch). In the kbase/blob configuration there is no
panfrost render node and PanVK finds no device; the `info` stage records
`/dev/dri`, the panfrost sysfs entries and the kernel's panfrost messages,
so a wrong configuration is visible in `info/system.txt`. The dEQP stages
use the GPU heavily: run them when nothing else needs the screen.

## Run

```
sudo ./run-on-device.sh drivers/<name>/panfrost_icd.json            # everything, ~10-40 min
sudo ./run-on-device.sh drivers/<name>/panfrost_icd.json --quick    # first contact, ~2 min
sudo ./run-on-device.sh /usr/share/vulkan/icd.d/panfrost_icd.aarch64.json   # a packaged Mesa
```

Results: `/var/log/panvk-device-tests/<date-time>/` (`--out DIR` to change).
Start with `SUMMARY.txt`; `PROGRESS` shows the last stage that started if
the tablet reset or hung.

Options: `--stages "clear tri"`, `--quick`, `--debug sync` or
`--debug sync,trace` (PANVK_DEBUG; `trace` writes pandecode dumps of every
job chain into the stage folder — use it for the three small stages, not
for dEQP), `--gl JSON` (the GL driver's glvnd vendor json; default
`gl/egl_vendor.json` next to the ICD json, `system` = the rootfs' Mesa
26.0.8 as a reference), `--gl-debug FLAGS` (PAN_MESA_DEBUG for the GL
stages, e.g. `sync,trace`), `--jobs N` (default 2), `--timeout S` per dEQP
case (default 60; GL stages 3 times that), `--stage-limit S` per dEQP stage
(default 1200; `deqp-gl` twice that), `--force`.

GL only: `sudo ./run-on-device.sh drivers/<name>/panfrost_icd.json --stages "gl-info gl-smoke deqp-gl-smoke deqp-gl"`.

## Stages (in order of risk)

| Stage | What | Passes when |
|---|---|---|
| `info` | uname, ICD json, `ldd` of the driver, `/dev/dri`, panfrost kernel messages, `vulkaninfo` (system vulkan-tools, through the bundled loader) | vulkaninfo lists `Mali-G57` with `driverName = panvk` |
| `clear` | `pvk-tri clear`: a render pass that only clears 256x256 RGBA8, then image-to-buffer copy | all pixels are 64,128,191,255 (checked), `clear/pvk-tri-clear.ppm` |
| `tri` | `pvk-tri tri`: one RGB triangle from `gl_VertexIndex` | about 28 % of pixels covered, centre is a mix summing to ~255, corner is the clear colour (checked), `tri/pvk-tri-tri.ppm` |
| `compute` | `pvk-tri compute`: one dispatch, `data[i] = 3*i + 7` | all 1024 values right (checked) |
| `smoke` | `pvk-smoke`: one frame with every command type a game or Zink uses (direct/indexed/indirect/instanced draws, points, lines, occlusion queries, 4x MSAA + resolve, 2-view multiview, layered clear, blit, compute direct/indirect, secondary command buffers), submitted twice | prints `pvk-smoke: OK`; values are printed, not checked; `smoke/pvk-smoke-color.ppm`, `-layer1.ppm` |
| `deqp-smoke` | 34 cases: `dEQP-VK.info.*`, `api.smoke.*`, `api.version_check.*` | |
| `deqp-draw` | 643 cases of `dEQP-VK.draw.renderpass.*` (simple, basic, indexed, indirect, instanced, divisor, scissor, depth bias/clamp, viewports, draw parameters) | |
| `deqp-compute` | 279 cases: `compute.pipeline.basic.*`, builtin vars, indirect dispatch, a sample of the rest, ssbo, ubo | |
| `deqp-pipeline` | 880 cases: samples of `pipeline.monolithic.*`, `texture.filtering/mipmap`, `renderpasses.renderpass1`, `api.copy_and_blit`, `api.image_clearing` | |
| `deqp-misc` | 739 cases: samples of glsl, binding_model, multiview.masks, occlusion queries, memory, rasterization, clipping, dynamic_state, fragment_operations, image, spirv_assembly, synchronization2, command buffers, descriptor indexing | |
| `gl-info` | `gles-smoke --info` through the GL driver: GL strings, limits, every GL/EGL extension (`gl-info/gl-info.txt`) | the `driver:` line is the libgallium of the given GL driver (not the rootfs' Mesa, not the libhybris EGL) |
| `gl-smoke` | `gles-smoke --strict`: two frames of texture uploads (15 kinds incl. ETC2/ASTC), direct/indexed/instanced/indirect draws (base vertex, first vertex, count 0, a command written by a compute shader), `EXT_multi_draw_indirect`, compute (shared memory, SSBO, image store, atomic counter, indirect dispatch), 4x MSAA resolves, `EXT_multisampled_render_to_texture`, transform feedback, occlusion query, PBO readback, blits | every readback check matches (`gles-smoke: OK`); each check reads a pixel that only the draw it names writes, so a MISMATCH names the broken draw. The same checks all match on the builder's llvmpipe |
| `deqp-gl-smoke` | 587 cases of `gl-main`: info, draws, indirect draws, compute, MSAA, FBOs, compressed textures, API groups, `KHR-GLES31.core.compute_shader` | |
| `deqp-gl` | `gl-main` = the builder's shim GL baseline list, 19 552 cases: dEQP-GLES2/3/31 (draws, indirect draws, base vertex, geometry/tessellation, compute, texture formats, compressed textures, FBOs, multisample, shaders, and the API groups: state queries, negative API, debug, program interface queries, uniform API, ...) and KHR-GLES2/3/31/32, KHR-GLESEXT, KHR-NoContext | |
| `vkcube` (not in the default) | system `vkcube`; needs a PanVK build with a window system and a session to present to | spins |

The two GL dEQP stages run `glcts` (one binary for dEQP-GLES2/3/31 and the
Khronos KHR-GLES* packages) through deqp-runner, one suite entry per test
package; a package that needs a newer GLES than the driver exposes (e.g.
KHR-GLES32 on a 3.1 driver) is listed in `not-run.txt` instead of run.
**Mesa CI runs the complete gles2/3/31-main and gles2/3/31-khr-main lists
on a Mali-G57 (mt8195) with no expected failure**
(`src/panfrost/ci/panfrost-g57-fails.txt` has no dEQP or KHR line), so a
dEQP-GLES2/3/31 or KHR-GLES2/3/31 line in `not-passed.csv` is a regression
of the branch or a fault of this tablet (KHR-GLESEXT, KHR-NoContext and
KHR-GLES32 are not in that CI job). Without a GL driver the `gl-*` stages
are skipped (not a failure).

`pvk-tri` buffers are pre-filled with `0xa5`, so "nothing was written"
(165,165,165,165) can be told apart from "black was written". A GPU job
that never completes is reported as `TIMEOUT` after 20 s; after a timeout in
`clear`/`tri`/`compute`/`smoke` the dEQP stages are skipped (`--force` to
run them anyway), because every case would wait for its own timeout.

For each stage the folder has `stdout.log`, `stderr.log`, `dmesg.txt` (kernel
messages during the stage) and, if any line mentions panfrost/mali/gpu/
faults, `dmesg.txt.gpu`. dEQP stages add `deqp-runner/results.csv`,
`failures.csv` and `not-passed.csv`.

## What to expect / reading results

- The driver is gated: the script sets `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1`.
- GL stages: the script puts the GL driver's folder and `lib/gl` (libglvnd
  1.7.0 of the builder: `libEGL.so.1`, `libGLESv2.so.2`,
  `libGLdispatch.so.0`, plus the `libEGL.so`/`libGLESv2.so` names dEQP
  opens, recreated if the copy lost the symlinks) first in
  `LD_LIBRARY_PATH`, sets `__EGL_VENDOR_LIBRARY_FILENAMES` to the vendor
  json and `EGL_PLATFORM=surfaceless`. The rootfs' own `libEGL.so.1` may be
  the libhybris wrapper around the Android blob; `gl-info` shows which
  `libgallium` was loaded.
- The tablet's own `libvulkan.so.1` is the libhybris wrapper for the Android
  blob. The script puts `lib/libvulkan.so.1` (Khronos loader 1.4.341) first
  in `LD_LIBRARY_PATH` and points `VK_ICD_FILENAMES`/`VK_DRIVER_FILES` at
  the given json, with implicit layers disabled.
- Shim numbers to compare with are in the builder's
  `~/src/mesa/t70/harness/baseline.txt`. On the shim rendering
  cases Fail by construction; on hardware they should Pass. A case that
  Passes on the shim and Fails on hardware is the interesting one.
- Kernel faults look like `panfrost ... js fault, js=N, status=...,
  head=0x..., tail=0x...` or `gpu sched timeout`; the `head` address is the
  job header — rerun the stage with `--debug sync,trace` and look that
  address up in the pandecode dump.

## Drivers shipped in `drivers/`

`drivers/<name>/` = `libvulkan_panfrost.so` (debug info stripped),
`panfrost_icd.json`, `INFO` (branch, commit), and for GL branches `gl/`
(`libgallium-*.so`, `libEGL_mesa.so.0`, `egl_vendor.json`; about 27 MB).
They are made on the builder by
`~/src/mesa/t70/harness/device-driver.sh <builddir> [name]`
(`GL=1` adds `gl/`) from debugoptimized builds of `build.sh` (asserts on).
These builds have no window system (`-Dplatforms=`): offscreen only, no
swapchain, no vkcube. They need libdrm, zlib, zstd, libudev, expat,
libstdc++, and for GL libLLVM 21 and libxml2 — all in the tablet rootfs.

## Contents

```
run-on-device.sh    the script
bin/deqp-vk         VK-GL-CTS 1.4.7.1 (stripped), bin/deqp-runner 0.24.0
bin/glcts           VK-GL-CTS 1.4.7.1 glcts (stripped): dEQP-GLES2/3/31, KHR-GLES*
bin/pvk-tri         clear / triangle / compute with self-checks (SPIR-V built in)
bin/pvk-smoke       the one-frame smoke test (reads smoke/*.spv)
bin/gles-smoke      the GLES smoke test with readback checks (--strict), --info
lib/libvulkan.so.1  Khronos loader
lib/gl/             libglvnd (libEGL, libGLESv2, libGLdispatch)
data/vulkan/        deqp-vk data (archive dir)
data/gl/            glcts data (archive dir: gl_cts/data, gles2, gles3, gles31)
caselists/          01-smoke ... 05-misc; gl/gl-smoke.txt, gl/gl-main.txt
src/                sources of pvk-tri, pvk-smoke and gles-smoke (src/build.sh <dir> builds the first two into <dir>)
drivers/            optional PanVK builds
VERSION, SHA256SUMS (check with: sha256sum -c SHA256SUMS)
```

Regenerate on the builder: `~/src/mesa/t70/harness/make-device-bundle.sh`
(`--gl-only` refreshes only the GL part of an existing bundle).
