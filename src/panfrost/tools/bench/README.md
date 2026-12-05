# panfrost measurement tools

Small programs for measuring what the panfrost GL driver and PanVK cost on
the CPU, how often they flush, blit and go to the kernel, and what code the
shader compilers produce. They are not built by meson: `build.sh` compiles
them against the system's loaders (libvulkan, libglvnd), and the Mesa build
they measure is picked at run time through the usual loader variables. They
run the same way on the drm-shim and on a device.

    ./build.sh OUTDIR

needs gcc, glslangValidator and the Vulkan, EGL and GLES development
headers.

| program | what it measures |
|---|---|
| `libpan_ioctl_count.so` | LD_PRELOAD library: DRM ioctls by name, with time spent in them, and DRM mmap/munmap calls. `PAN_IOCTL_COUNT_REPORT=1` prints the totals at exit; the programs below read them through `pan_ioctl_count_snapshot()` (see `pan_ioctl_count.h`). |
| `pvk-recbench` | Vulkan command recording: CPU time per draw for ten recording patterns, vkEndCommandBuffer, vkQueueSubmit and the wait, and the ioctls of recording and submission. One JSON line per case. |
| `pgl-frames` | GL frame workloads (shell, Qt Quick list, browser compositor, glmark2-like scenes, a readback frame) at the panel size: draws, CPU time, ioctls, BO creations and the driver's performance messages per frame (flush reasons, staging blits, layout transitions). One JSON line per scene. |
| `pan-shaderdb` | Compiles `.shader_test` files on a GLES context and prints the compiler's statistics per stage (instructions, cycles, registers, spills, threads, ...) and the link and first-draw times, one tab-separated line each. |
| `capture-shaders.sh` | Runs a GL program with `MESA_SHADER_CAPTURE_PATH` and keeps each distinct program it links as `<sha1>.shader_test`. |
| `shaderdb-compare.py` | Compares two `pan-shaderdb` runs per stage: totals, helped/hurt counts, occupancy, spills, compile time, biggest changes. |
| `bench-table.py` | Prints the JSON lines of `pvk-recbench` / `pgl-frames` as a table, optionally with the change from an earlier run. |

The statistics and the performance messages come from the driver through
`KHR_debug` (a debug context), so no `PAN_MESA_DEBUG` flag or stderr parsing
is needed.

## Running

On a device, with an installed or built Mesa:

    LD_PRELOAD=OUTDIR/libpan_ioctl_count.so OUTDIR/pgl-frames > frames.json
    LD_PRELOAD=OUTDIR/libpan_ioctl_count.so OUTDIR/pvk-recbench > rec.json

On the drm-shim, preload the counter before the shim so that it sees the
calls first, and point the loaders at the build (`VK_ICD_FILENAMES`,
`__EGL_VENDOR_LIBRARY_FILENAMES`, `LD_LIBRARY_PATH`), with `PAN_GPU_ID` set
to the GPU to emulate:

    LD_PRELOAD=OUTDIR/libpan_ioctl_count.so:BUILD/src/panfrost/drm-shim/libpanfrost_noop_drm_shim.so \
       OUTDIR/pvk-recbench --draws 1000 --iters 20

Nothing executes on the shim: the times are the driver's CPU cost alone,
and anything that waits for the GPU (fences, readbacks, BO waits) returns
at once. Counts (submits, flushes, blits, BO cache traffic) are the same as
on a device for the same driver state, but the BO cache depends on BOs
becoming idle, which happens at once on the shim.

`pgl-frames --scene LIST` runs some scenes only; `--frames`, `--warmup` and
`--size` set the measured frames, the frames run before measuring and the
window size. `pvk-recbench --case LIST` picks cases; `--reset` chooses how a
command buffer is recycled between iterations (pool reset, release, or
per-buffer reset).

## Comparing shader compilers

`shaders/` holds a small set of GLSL ES programs: UI and compositor
shaders, lit 3D meshes, 2D filters and compute kernels. The 9-tap blur uses
the usual weights of a Gaussian sampled between texels, and the rounded
shape the usual rounded-box distance function.

UI shaders that follow Qt Quick's own (the scene-graph materials of Qt 5
and Qt Graphical Effects) are kept outside this tree, as Qt's shaders are
not under the MIT license. Keep such a set in a directory of its own and
pass its files to `pan-shaderdb` along with those of `shaders/`, as with
`QT_SHADERS/` below.

Captured programs of real applications or of test suites make a larger
set:

    capture-shaders.sh corpus/ glmark2-es2-wayland
    capture-shaders.sh corpus/ deqp-gles3 --deqp-case='dEQP-GLES3.functional.shaders.*' ...

Programs from suites that make every compilation unique (dEQP's compiler
performance cases add a random suffix to every name and a random constant)
are kept once per compilation; drop the copies before comparing, or they
weigh more than the rest.

Then compile the sets once per configuration and compare, for example Kraid
against the C backend on Valhall:

    PAN_USE_KRAID=all  pan-shaderdb shaders/*.shader_test QT_SHADERS/*.shader_test corpus/*.shader_test > kraid.tsv
    PAN_USE_KRAID=none pan-shaderdb shaders/*.shader_test QT_SHADERS/*.shader_test corpus/*.shader_test > c.tsv
    shaderdb-compare.py c.tsv kraid.tsv

`pan-shaderdb --es 3.0` creates an ES 3.0 context instead of 3.1. Files the
driver cannot compile print `ERROR`, files that crash it `CRASH`; the rest of
the run goes on.

A vertex shader that runs as IDVS reports two shaders, `position` and
`vertex` (varyings). The threads statistic is the occupancy: on Valhall a
shader using at most 32 registers runs with twice the threads of one using
more.
