# mesa-harness: drm-shim test harness for panfrost GL and PanVK on Valhall v9 (Mali-G57, JM)

Everything here is on the builder VM (`orb -m builder -u builder bash -c '...'`;
its home is on the Mac at `~/OrbStack/builder/home/builder`), in three places:

- `~/src/mesa`: the one Mesa checkout, branch t70pro of
  https://github.com/t70-pro-multi-os/mesa.git. No other branch, worktree or
  clone of it is kept, and builds write nothing into it.
- `~/src/mesa/t70/harness` (`H` below): this folder of the Mesa checkout. Scripts, documents,
  case lists, baselines and the sources of the test programs; the scripts
  write nothing into it.
- `~/work/mesa-harness` (`W` below; `MESA_HARNESS_WORK` moves it): everything
  the scripts make. Build environment, in no repository; RECOVERY.md says how
  it comes back.

```
~/work/mesa-harness/
build/<name>/         Mesa build directories of build.sh (real directories, e.g. build/t70pro)
ccache/               compiler cache of the Mesa and dEQP-VK builds, 20G cap
runs/                 default output of the run and smoke scripts (delete your own when done)
locks/                build and shim slot locks (do not touch)
bin/                  test programs built from this folder, with their SPIR-V and headers:
                      bin/smoke, bin/hw-hardening, bin/perf-batch, bin/foundation/..., bin/notes/...
deqp/                 VK-GL-CTS 1.4.7.1: src/, build/ (deqp-vk), build-gles/ (deqp-gles2/3/31,
                      glcts), vk-master.txt, gles-master.txt, gl-master.txt

~/src/mesa/t70/harness/
build.sh              meson + ninja, ccache, nice, -j4, build slots
test.sh               panfrost unit tests
smoke.sh              offscreen smoke test on the shim (+ pandecode check, + v7/v10 regression)
run-shim.sh           dEQP-VK on the shim through deqp-runner; --trace for one case
pandecode-check.sh    decode-error report for PANVK_DEBUG=trace dumps
crash-reasons.sh      shim artifact or driver bug? one line per Crash/Timeout of a run
group-table.sh        per-group status table of a results.csv
shim-env.sh           source it to run anything by hand on the shim
build-cts.sh          builds deqp/ (VK-GL-CTS 1.4.7.1, deqp-vk)
caselists/            baseline.txt (19 953 cases), device/*.txt, make-caselists.sh,
                      gl-baseline.txt (19 552 GLES/KHR cases), make-gl-caselists.sh
baseline.txt          numbers of the reference build, feat/integration-2 cc29a809e8f (read this before comparing)
baseline/             results.csv etc. of that build, unstable.txt
baseline.old-f68fa3c/ the reference before it (panvk-v9 f68fa3c)
smoke/                pvk-smoke.c, pvk-tri.c, shaders, build.sh; gles-smoke.c, build-gl.sh
GLES (gallium panfrost), see "GLES on the shim":
run-shim-gl.sh        dEQP-GLES2/3/31 + KHR-GLES* on the shim through deqp-runner; --trace for a few cases
smoke-gl.sh           offscreen GLES smoke test: llvmpipe reference, shim (+ pandecode check, + v7/v10)
smoke-zink.sh         Zink on PanVK: GL/GLES version reached, what the next versions lack, GL 2.1 scene
run-shim-zink.sh      dEQP-GLES*/KHR-GLES* through Zink on PanVK; ES_OVERRIDE= for packages above the version reached
shim-gl-env.sh        source it to run any EGL/GLES program by hand on the shim
crash-reasons-gl.sh   shim artifact or driver bug? for run-shim-gl.sh runs (reruns some cases alone)
build-cts-gles.sh     builds deqp/build-gles (deqp-gles2/3/31, glcts, surfaceless)
baseline-gl.txt       GLES numbers of the same build (read this before comparing)
baseline-gl/          results.csv etc. of that run, unstable.txt
baseline-gl.old-b60cc8e/ the reference before it (feat/queries b60cc8e)
device-bundle/        sources of the tablet bundle (run-on-device.sh, README.md)
make-device-bundle.sh assembles ~/out/panvk-device-tests (--gl-only: its GL part)
device-driver.sh      adds the PanVK .so of a build to the bundle (GL=1: + the GL driver)
logs/base-warnings.txt the warning lines of the reference build; build.sh compares every build with it
hw-hardening/, foundation/, perf-batch/   test programs and checks of the earlier feature work
```

## The five commands

```
H=~/src/mesa/t70/harness W=~/work/mesa-harness
$H/build.sh ~/src/mesa $W/build/t70pro                             # everything; add ninja targets to build less
$H/test.sh $W/build/t70pro                                         # 14/14 on t70pro
$H/smoke.sh $W/build/t70pro                                        # must end with "smoke.sh: ALL OK"
$H/run-shim.sh $W/build/t70pro $H/caselists/baseline.txt           # ~12 min; compares with baseline/ by itself
$H/run-shim.sh $W/build/t70pro 'dEQP-VK.draw.renderpass.indirect_draw.*'     # any glob (comma separated list allowed)
$H/run-shim.sh --trace $W/build/t70pro dEQP-VK.api.smoke.triangle  # one case under pandecode
```

Work happens on t70pro in `~/src/mesa`. The branches of the earlier work
(`panvk-v9` and the `feat/<key>` branches built on it) are merged into t70pro
and no longer exist. To build something other than the checkout as it is (an
older commit to compare with, an experiment), use a temporary copy under
`~/src/wt/<name>`, for example
`git -C ~/src/mesa worktree add --detach ~/src/wt/<name> <commit>`; build it
into `$W/build/<name>` and remove both when done
(`git -C ~/src/mesa worktree remove ~/src/wt/<name>`, `rm -rf $W/build/<name>`).
What is worth keeping is committed on t70pro, not kept in a copy.

Commits: with the project's author identity (`git -c user.name=... -c user.email=... commit ...`)
with explicit paths, no `git add -A`, no push/amend/force. The clone's `origin`
is the public GitHub fork — never push from here.

## build.sh

`build.sh <srcdir> <builddir> [ninja targets]`, e.g.
`build.sh ~/src/mesa ~/work/mesa-harness/build/t70pro`

- First call runs `meson setup` with the options of the earlier work
  (REPORT.md `scripts/configure.sh`): `-Dbuildtype=debugoptimized
  -Db_ndebug=false -Dvulkan-drivers=panfrost -Dgallium-drivers=panfrost
  -Dplatforms= -Dglx=disabled -Dgbm=disabled -Degl=enabled
  -Dtools=drm-shim,panfrost -Dbuild-tests=true -Dvulkan-beta=true
  -Dllvm=enabled -Dmesa-clc=enabled`, compilers `ccache gcc` / `ccache g++`
  (gcc 15.2, rustc 1.93.1 for Kraid, meson 1.10.1). That gives
  `libvulkan_panfrost.so` (all arches v6..v14), the panfrost gallium driver
  (libgallium + surfaceless EGL), src/panfrost tests, the panfrost drm-shim
  and the panfrost tools (2170 ninja steps). Extra options at first setup:
  `MESON_ARGS='-Dgallium-drivers=panfrost,zink' build.sh ...`; later use
  `meson configure <builddir> -D...`, which the next build.sh call applies.
- Then `nice -n 10 ninja -j4` (`JOBS=` to lower; do not raise while others
  build).
- **`<builddir>` is the real build directory**, used where it is given (no
  symlink) and outside the source tree; `~/work/mesa-harness/build/<name>` is
  the place. The build writes nothing into `<srcdir>`:
  - `PYTHONDONTWRITEBYTECODE=1` keeps Mesa's Python generators from leaving
    `__pycache__` there;
  - meson always unpacks the Rust crates of Kraid (`subprojects/*.wrap`) into
    `<srcdir>/subprojects`. So build.sh runs meson and ninja in a private
    mount namespace (`unshare --user --map-root-user --mount`) in which
    `<srcdir>/subprojects` is an overlay whose upper layer is
    `<builddir>/subprojects-overlay`: the crates and meson's lock file land
    in the build directory. **Build only through build.sh**: a plain
    `ninja -C <builddir>` does not see the crates, takes the build files for
    out of date and reruns meson outside the overlay, which unpacks the
    crates into `<srcdir>/subprojects`. `test.sh`, the run scripts and
    `meson configure` work outside.
- ccache: `~/work/mesa-harness/ccache` (20G cap), `CCACHE_BASEDIR=<srcdir>`,
  `CCACHE_NOHASHDIR`. ccache only hits when the compiler command lines are
  identical, and meson puts the relative path from the build directory to
  the source tree in every command. Builds of one tree in different
  directories of `~/work/mesa-harness/build` have the same relative path and
  share the cache; a copy of the tree at another path (`~/src/wt/<name>`)
  does not hit what the builds of `~/src/mesa` cached, its first build
  compiles everything. Because the cache ignores the working directory, the
  DWARF compile directory of a cached object can name another build
  directory. Symbols and line numbers are right; if gdb shows the wrong
  source text, `set substitute-path`.
- Rust is not cached, and Kraid's chain (`libkraid_rs.rlib` ->
  `libkraid.a` -> `kraid_test`, 2-2.5 min each, one after the other) sets
  the floor: **a fresh build directory takes about 6 minutes** at `-j4` even
  with every C file cached (5.5 min measured, on a loaded machine; on the
  idle builder with `JOBS=12` a first build with an empty cache took
  2.5 min). After that ninja only rebuilds what changed; a change in the
  compiler headers that Kraid's bindgen reads costs the Rust chain again.
  OpenCL kernels (libpan, `mesa_clc`) and generated sources are not cached
  either (about 20 s each).
- At most 4 builds run at once (`SLOTS`; flock slots in
  `~/work/mesa-harness/locks`, `build-cts-gles.sh` takes one too); a 5th
  waits and says so. Run one build at a time yourself.
- Output is also in `<builddir>/build-last.log`; the script ends with the
  warning lines of this run and which of them are not in the base build
  (`logs/base-warnings.txt` of this folder: the base has exactly one,
  the upstream Rust warning "function `fold_cases_fsincos` is never used").
  ninja only prints warnings for what it recompiled: for a full check
  `touch` the files of your series or look at the first build of a fresh
  build directory.

## Shim: what it can and cannot tell

`shim-env.sh <builddir>` sets `VK_ICD_FILENAMES`/`VK_DRIVER_FILES` to the
build's devenv ICD, `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1`, `PAN_GPU_ID=9093`
(Mali-G57; `7212` = G52/v7, `a867` = G610/v10), `MESA_SHADER_CACHE_DISABLE`,
disables implicit layers and defines `shim <cmd>` which runs a command with
`LD_PRELOAD=<build>/src/panfrost/drm-shim/libpanfrost_noop_drm_shim.so`:

```
. $H/shim-env.sh $W/build/t70pro; shim vulkaninfo --summary; shim $W/bin/smoke/pvk-smoke $W/bin/smoke
```

(`smoke/build.sh` builds `pvk-smoke` and the SPIR-V it reads into
`$W/bin/smoke`; `smoke.sh` does that on first use.)

The shim executes nothing: readbacks are zero, queries never become
available, `Unknown DRM_IOCTL_PANFROST_GET_PARAM 43` on stderr is noise.
So on the shim:

- rendering and compute cases **Fail by construction**; a Fail means nothing;
- the signal is **Crash / Timeout / assert**, the pass rate of API-only
  cases, and **pandecode** accepting the descriptors and job chains;
- `pvk-tri` (`smoke/pvk-tri.c`, made for the tablet) reports WRONG RESULT
  here; that is expected.

Anything about pixels, compute results, faults or performance is
"to verify on device".

Not every Crash is a driver bug. `crash-reasons.sh <run outdir>` (run-shim.sh
calls it) gives every Crash/Timeout a class:

| Class | Meaning | Ignore? |
|---|---|---|
| `shim:query-never-available` | occlusion-query `WAIT` returns `VK_ERROR_DEVICE_LOST`: nothing ever writes query availability | yes |
| `shim:device-lost` | a later `vkQueueSubmit` in the same process after such a lost wait; **order dependent**, flips between Crash and Fail from run to run | yes |
| `shim:no-dmabuf-export` | `getMemoryFdKHR` fails on the shim, CTS aborts and then segfaults in its own cleanup (`synchronization2.cross_instance`) | yes |
| `shim:heap` | the shim's fake heap ran out (`util_vma_heap` assert; seen by the earlier work in `memory.allocation`) | yes |
| `runner:unparsed-result` | the case finished (Fail) but printed text in front of its result line; deqp-runner saw no result (`fragment_operations.early_fragment`) | yes |
| `DRIVER:assert` | assertion / `UNREACHABLE` in Mesa | **no** |
| `DRIVER:rust-panic` | panic in Kraid | **no** |
| `DRIVER:signal` | SIGSEGV etc. without a recognised reason | **no** |
| `timeout` | killed after `TIMEOUT` seconds | look |

## run-shim.sh

`run-shim.sh <builddir> <caselist file | glob[,glob]> [outdir]`
— deqp-runner 0.24.0 (`~/.cargo/bin`), 4 jobs, 120 s per case
(`TIMEOUT=`), `FRACTION=N` for every Nth case, `PAN_GPU_ID=` for another
GPU. At most 2 runs at once (slots). Prints the counts, the Crash and
Timeout lists, the crash classes (`<outdir>/crash-reasons.txt`) and, for GPU
9093, **"worse than the base build"**: cases that are in
`baseline/results.csv` and went to Crash/Timeout or from Pass to something
else (`worse-than-base.txt`; every other status change is in
`changed-other.txt`, e.g. Skip -> Fail when you expose a feature).
**Exit status 1 = there are crashes/timeouts that the base build's baseline
does not have** (`new-crashes.txt`); the base's own 116 do not count. A case
that is not in the baseline list at all counts as new, and so does every
crash with another `PAN_GPU_ID`. Cases of `baseline/unstable.txt` (their
status depends on what ran before them in the same deqp process) never
count as worse or as new crashes, unless `crash-reasons.sh` puts the crash
in a `DRIVER:` class (`unstable-ignored.txt` is what the run left out).
"The base build" is the build `baseline.txt` names: feat/integration-2
`cc29a809e8f`, which is in t70pro; its build directory is gone.
`group-table.sh <results.csv> [depth]` prints the per-group table.
A glob is matched against the vk-default mustpass of CTS 1.4.7.1
(`~/work/mesa-harness/deqp/vk-master.txt`, 3 215 124 cases) — cases outside
the baseline list have no base result, so when you need a comparison run the
same glob on a build of the commit you compare with first (a temporary copy,
see "The five commands"; `base` below):

```
$H/run-shim.sh $W/build/base 'dEQP-VK.transform_feedback.simple.*' $W/runs/base-xfb
$H/run-shim.sh $W/build/t70pro 'dEQP-VK.transform_feedback.simple.*' $W/runs/t70pro-xfb
diff <(sort $W/runs/base-xfb/deqp-runner/results.csv | cut -d, -f1,2) <(sort $W/runs/t70pro-xfb/deqp-runner/results.csv | cut -d, -f1,2)
```

`run-shim.sh --trace <builddir> <case> [outdir]` runs one case directly with
`PANVK_DEBUG=trace` (`PANVK_DEBUG_EXTRA=sync` to add flags), keeps the
pandecode dumps in the output folder and runs `pandecode-check.sh` on them.
Decode errors = `// XXX:` lines (null/invalid pointer, buffer overrun,
missing shader descriptor, ...), `invalid FBD tag`, `Access to unknown
memory`/asserts on stderr, and `XXX: INVALID` enum values other than the
three the base emits on purpose (unused attribute slots, the conversion word
of buffer descriptors, the unused Z/S target of a ZS/CRC extension). The
summary lists job headers by type and how many have Suppress Prefetch set —
check that every GPU-patched job is among them.

## dEQP

- Source `~/work/mesa-harness/deqp/src` (tag `vulkan-cts-1.4.7.1`, the
  version Mesa CI pins in `.gitlab-ci/container/build-deqp.sh`), build
  `~/work/mesa-harness/deqp/build` (Release, gcc, `-j4`), binary
  `~/work/mesa-harness/deqp/build/external/vulkancts/modules/vulkan/deqp-vk`
  (`DEQP_DIR` moves the whole `deqp/` for every script). Build environment,
  in no repository; `build-cts.sh` makes it (22 min at `-j4`; the fetch of
  the externals needs the network).
- `caselists/baseline.txt`: 19 953 cases, deterministic sample
  (`caselists/make-caselists.sh`). Complete groups: info, api.smoke,
  api.version_check, api.device_init, api.command_buffers, draw.renderpass
  (without multi_draw and AHB), conditional_rendering, geometry,
  tessellation, clipping, dynamic_state, fragment_operations,
  descriptor_indexing, depth, query_pool without statistics. Samples:
  draw multi_draw (1/12), draw.dynamic_rendering (1/60), multiview (1/2),
  pipeline.monolithic (1/200), compute.pipeline (1/30), statistics queries
  (1/40), transform_feedback (1/200), rasterization (1/25), texture (1/40),
  renderpasses (1/40, 1/80), glsl, binding_model, image, robustness, ssbo,
  ubo, spirv_assembly, memory, synchronization2, subgroups, copy_and_blit,
  image_clearing, api.buffer.

## Baseline of the reference build (feat/integration-2, cc29a809e8f)

See `baseline.txt` (counts, how to read them, crash classes, order
dependence, per-group table) and `baseline/` (`results.csv`, `Crash.txt`,
`crash-reasons.txt`, `groups*.txt`, `crash-logs/`, `unstable.txt`,
`results-rerun*.csv`, `results-reversed.csv`, `results-shuffled.csv`,
`order-changes.txt`). The reference before it (panvk-v9 `f68fa3c`) is
`baseline.old-f68fa3c/`.

`caselists/baseline.txt`, 19 953 cases, 4 jobs, 11 to 12 min, default
driconf (`panvk_enable_gs_xfb` off):

| Pass | Fail | Skip | Crash | Timeout |
|---|---|---|---|---|
| 1058 | 7994 | 10785 | 115 | 1 |

- Pass is API-only; Fail is "nothing executes"; Skip is NotSupported
  (geometry 200, tessellation 1114 and transform_feedback 669 are behind
  `panvk_enable_gs_xfb`; multi_draw 752 and statistics queries 470 are
  skipped completely).
- All 116 crashes/timeouts are shim or runner artifacts (80 query waits,
  19 follow-up device-lost, 6 dma-buf export, 10 unparsed results,
  1 compile-time timeout in `spirv_assembly.constant_data`). There is no
  `DRIVER:` class in the baseline: one in your run is yours.
- Two more runs of the same list give the same status for every case. The
  same cases in two other orders (`tac`, `shuf --random-source=<(yes)`)
  change 139 and 124 statuses: a device lost by a query wait takes the
  following cases of its process with it, and some cases read memory an
  earlier case left. The 190 cases involved are `baseline/unstable.txt`
  (occlusion queries 87, multiview 44, api.image_clearing 22, ...);
  `run-shim.sh` leaves them out of "worse" and of the new crashes. The cut
  into processes changes when a branch exposes a feature, so a flip of a
  case outside that list is not proof of a regression: run the case alone
  on both builds.

To refresh the baseline for another reference build: run the list three
times (`results.csv`, `results-rerun.csv`, `results-rerun2.csv`), once
reversed and once shuffled as above, write every case whose status differs
from `results.csv` in any of them to `unstable.txt`, copy `summary.txt`,
`failures.csv`, `Crash.txt`, `Timeout.txt`, `crash-reasons.txt` and the
`c*.log` files (`crash-logs/`), make the tables with `group-table.sh`
(depth 2 and 3), keep the old directory as `baseline.old-<short sha>` and
update `baseline.txt`. The GL baseline is made the same way (`gl-info.txt`,
`not-run.txt`, `suite.toml`, `Missing.txt` on top; tables of depth 3 and
4); its `unstable.txt` also keeps the cases of the previous one.

## GLES on the shim (panfrost gallium driver)

Every build of `build.sh` also has the panfrost gallium driver and the
surfaceless EGL platform (glvnd vendor library `src/egl/libEGL_mesa.so` +
`src/gallium/targets/dri/libgallium-*.so`). **The builder also has the
system Mesa 26.0.8 installed** (`libegl-mesa0`): a GL program only uses your
build's driver with the environment of `shim-gl-env.sh`, and the scripts
below refuse to run when anything else gets loaded.

```
H=~/src/mesa/t70/harness W=~/work/mesa-harness
$H/smoke-gl.sh $W/build/t70pro                                      # must end with "smoke-gl.sh: ALL OK"
$H/run-shim-gl.sh $W/build/t70pro $H/caselists/gl-baseline.txt      # compares with baseline-gl/ by itself; exit 0 required
$H/run-shim-gl.sh $W/build/t70pro 'dEQP-GLES31.functional.draw_indirect.*'   # any glob of the gles2/3/31 and khr mustpass lists
$H/run-shim-gl.sh $W/build/t70pro 'KHR-GLES31.core.compute_shader.*'
$H/run-shim-gl.sh --trace $W/build/t70pro dEQP-GLES31.functional.draw_indirect.draw_arrays_indirect.first.first_1
. $H/shim-gl-env.sh $W/build/t70pro; shim $W/bin/smoke/gles-smoke --info  # GL_VERSION, limits, every GL/EGL extension
```

**shim-gl-env.sh `<builddir>`** sources `shim-env.sh` (`SHIM_LIB`,
`PAN_GPU_ID`, `MESA_SHADER_CACHE_DISABLE`, `shim <cmd>`) and sets
`__EGL_VENDOR_LIBRARY_FILENAMES` to the build's `devenv_glvnd_egl.json` (so
libglvnd never loads the system vendor), `LD_LIBRARY_PATH` to the build's
`gallium/targets/dri` and `egl`, `DRIRC_CONFIGDIR` to the driconf files of
the build's source tree (from `meson-info`) and `EGL_PLATFORM=surfaceless`.
Programs link the system libglvnd (`-lEGL -lGLESv2`), as the dEQP binaries
do. Driver options as usual: `PAN_MESA_DEBUG=trace` (pandecode of every
submitted job chain, one dump file per gallium flush,
`PANDECODE_DUMP_FILE=<dir>/pandecode.dump`),
`perf` (the driver's performance warnings on stderr), `sync`, `gl3`, ...

**dEQP GLES binaries** (`build-cts-gles.sh`): the same VK-GL-CTS 1.4.7.1
checkout, `-DDEQP_TARGET=surfaceless`, only `deqp-gles2`, `deqp-gles3`,
`deqp-gles31` (`~/work/mesa-harness/deqp/build-gles/modules/<m>/`, data next to each
binary) and `glcts` (`build-gles/external/openglcts/modules/glcts`, the
Khronos conformance suite: KHR-GLES2/3/31/32, KHR-GLESEXT, KHR-NoContext,
KHR-Single-GLES31/32). No ccache (keeps the shared Mesa cache for Mesa),
takes one build slot; deqp-gles*: 976 steps, 5.5 min at `-j4`, 0.39 GB
while building; glcts on top: 9 min, 0.61 GB while building; **0.3 GB
kept** (objects, static libraries and precompiled headers are deleted after
the link; half of what is left is glcts' case lists). `TARGETS=glcts
build-cts-gles.sh` rebuilds one binary without relinking the others.
Case lists: aosp mustpass `gles2/3/31-main` (99 745 cases,
`~/work/mesa-harness/deqp/gles-master.txt`) and the khronos `gles2/3/31/32-khr-main`,
`gles32-khr-glesext`, `noctx` and `single` lists; all of them together are
`~/work/mesa-harness/deqp/gl-master.txt` (125 439 cases, what globs match against).
**dEQP-EGL does not run here**: the surfaceless target of dEQP has no EGL
platform (`FATAL ERROR: EGL is not supported`), it needs a window system;
the EGL extension list is compared through `gles-smoke --info` (below).

**run-shim-gl.sh** `<builddir> <caselist file | glob[,glob]> [outdir]` —
same options and outputs as `run-shim.sh` (`JOBS` up to 4, `TIMEOUT`,
`FRACTION`, `PAN_GPU_ID`, `NO_SLOT`; it shares the two shim slots with
`run-shim.sh`), plus `GROUP` (default 250, see below). Runs `deqp-runner
suite` with one entry per binary and test package: `deqp-gles2/3/31` for
`dEQP-GLESn.*`, `glcts` for each KHR package (glcts makes one context per
package and exits on the first it cannot create, taking the rest of its
deqp process with it). A package that needs a newer GLES than the build
exposes (KHR-GLES32 and KHR-Single-GLES32 on a 3.1 driver) is not run and
listed in `not-run.txt`. 256x256 pbuffer, config `rgba8888d24s8ms0`.
Checks first: `gles-smoke --info` must show the libgallium of
`<builddir>`, and for the dEQP-GLES entries deqp-runner's `renderer_check`
(`Panfrost`) and `version_check` (`git-<sha>` of the build's
`src/git_sha1.h`) must match. Then:

- counts, the Crash/Timeout/Missing lists (`Missing` = no result because
  the deqp process of the group died at an earlier case) and a class for
  every one of them (`crash-reasons-gl.sh`, table below);
- for GPU 9093 (or any GPU with `BASE_RESULTS=<results.csv>`), against
  `baseline-gl/`: **worse than the base** (`worse-than-base.txt`): Pass ->
  anything but Skip, anything -> Crash/Timeout/Missing, and anything ->
  Skip (`lost support`: a feature or extension is no longer exposed; on the
  shim most rendering cases Fail, so Fail -> Skip is the main sign of a
  lost feature). Cases of `baseline-gl/unstable.txt` never count. Every
  other change is in `changed-other.txt` with a count per kind
  (Skip -> Fail when you expose something);
- **extensions and limits** (`gl-info-diff.txt`): the `gl-ext`, `egl-ext`,
  `egl-client-ext` and `limit` lines of `gles-smoke --info` against
  `baseline-gl/gl-info.txt` (or the `gl-info.txt` next to `BASE_RESULTS`):
  added / REMOVED extensions, raised / LOWERED limits, a changed
  GL_VERSION or GLSL version. This is what Mesa CI's `extensions_check`
  does for the G57 job;
- **exit status 1** when there are crashes/timeouts/missing results the
  base does not have (`new-crashes.txt`), any case worse than the base, or
  any extension or limit lost; 2 = it could not run; 0 otherwise. The last
  line says which.

deqp-runner shuffles every suite entry with a fixed seed and cuts it into
groups of min(ceil(N/JOBS), GROUP) cases (N = cases of that entry), one
deqp process per group. Some shim results depend on what earlier cases of
the same process left in memory, so a case can change status when the cut
changes. With `GROUP=250` every entry with N >= 1000 is cut the same way
for any `JOBS` up to 4; in the baseline list that is all but khr-gles2
(131 cases) and khr-noctx (14), so compare with `JOBS=4` (the default), as
the baseline ran. `summary.txt` records the cut (`# jobs=4 group<=250
fraction=1 cases/group: gles2:1486/250 ...`) and the script prints a NOTE
when it differs from the base's. A glob run is cut
differently from the baseline list, so compare a glob run of a branch with
the same glob on the base (`BASE_RESULTS=`), as for Vulkan.

Crash classes of `crash-reasons-gl.sh`:

| Class | Meaning | Ignore? |
|---|---|---|
| `shim:heap` | the shim's fake heap ran out (`util_vma_heap` assert) | yes |
| `shim:gpu-written-indirect` | `draw_indirect.compute_interop.*compute_cmd*`, asserting in `util_bitpack_sint` (v9) or `pipe_buffer_map_range` (v7), **and Fail when the script reruns it alone** (`deqp -n <case>`, same environment). The draw command is written by a compute shader that never runs on the shim; `util_draw_indirect` (the CPU emulation of indirect draws) reads what earlier cases of the process left in that memory. On v9 a DrawArraysIndirect `first` above INT32_MAX goes into the signed `PRIMITIVE.base_vertex_offset` (`jm_emit_primitive`, pan_jm.c) and `util_bitpack_sint` asserts: a debug assert on a legal command, not only a shim artifact (the GPU indirect-draw work removes this CPU path). Without the confirming rerun the case stays `DRIVER:assert`. | yes, unless your branch changes indirect draws |
| `runner:unparsed-result` | the case finished but printed text in front of its result line | yes |
| `missing` | no result: its process died at an earlier case (look at that one) | look at the earlier one |
| `DRIVER:assert` / `DRIVER:rust-panic` / `DRIVER:signal` | Mesa assert or `UNREACHABLE` / Kraid panic / SIGSEGV etc. | **no** |
| `timeout` | killed after `TIMEOUT` seconds | look |

`--trace <builddir> <case or deqp pattern>` runs the case(s) in one
`deqp-gles*`/`glcts` process with `PAN_MESA_DEBUG=trace,perf`
(`PAN_MESA_DEBUG_EXTRA=` adds flags), runs `pandecode-check.sh` on the dumps,
counts the perf warnings and prints the size of the dumps. It refuses a
pattern that matches more than `TRACE_MAX` (default 20) cases of the
mustpass lists (a draw-heavy case writes about 1 MB of dumps). What the shim
can tell is the same as for Vulkan (rendering Fails by construction;
Crash/assert, API-only Pass and pandecode are the signal). GL-specific
signal: the perf warnings, e.g. `Emulating indirect draw on the CPU`
(every indirect draw goes through `util_draw_indirect` on the base) and
`Emulating transform feedback`.

**smoke-gl.sh** `<builddir> [outdir]`:

0. runs `gles-smoke --strict` (`smoke/build-gl.sh` builds it into
   `$W/bin/smoke`) on the **system Mesa's llvmpipe**
   (reference): every readback check must match there, which proves the
   expected values of the test itself (`REFERENCE=0` skips it);
1. runs it on the shim as G57: must print `gles-smoke: OK` (no GL error,
   every shader compiled, the build's driver loaded);
2. again with `PAN_MESA_DEBUG=trace,perf`: pandecode-check must be clean;
   the perf warnings are listed;
3. as G52 (v7) and G610 (v10, CSF): must still be OK.

`gles-smoke` (GLES 3.1, surfaceless, two frames): uploads of 15 texture
kinds (RGBA8 TexImage/TexSubImage/GenerateMipmap, TexStorage levels, RGB8
odd size with alignment 1, PBO, 2D array, 3D, cube, RGBA16F, RGB10_A2,
SRGB8_A8, RGBA8UI, R11G11B10F, DEPTH24, ETC2, ASTC 4x4); direct, indexed
u8/u16/u32 (each in its own scissor box), a primitive-restart strip whose
missing restart would draw outside its box, instanced (elements 4
instances, arrays 3, divisor, blended), `DrawElementsIndirect` (3
instances, base vertex 4), an indirect command with count 0,
`DrawArraysIndirect` (2 instances, first 4), an indirect draw whose command
a compute shader writes, `EXT_multi_draw_indirect` (MultiDrawElements with
3 commands at stride 32, a count-0 command in the middle, base vertex and
first index; MultiDrawArrays with 2 packed commands); points, lines,
blend/depth/stencil/scissor, two render targets, occlusion query, transform
feedback with rasterizer discard; compute with shared memory, SSBO, image
store and atomic counter, `DispatchCompute`, `DispatchComputeIndirect`, a
0-group dispatch; 4x MSAA texture + renderbuffer resolves,
`EXT_multisampled_render_to_texture`, `texelFetch` of a sample; ReadPixels
to memory and to a PBO, CopyTexSubImage2D, scaled linear blit, a fence.
**41 readback checks** (40 where `EXT_multisampled_render_to_texture` is not
exposed, as on llvmpipe). Every tested draw lands on pixels no later draw
touches, so each check isolates one draw, and a draw that ignores its base
vertex, first vertex, first index, count or instance count fails its own
check (each of these was tried on llvmpipe by changing the command). On the
shim they are all MISMATCH (`--strict` makes them count, for the tablet).
On the feat/queries build the G57 trace has 72 MALLOC_VERTEX / 10 compute
/ 86 fragment / 40 fullscreen / 4 not-started jobs, 4 suppress-prefetch,
and 18 `Emulating indirect draw on the CPU` (9 indirect commands per frame).

`gles-smoke --info` prints `driver: <libgallium path>`, the GL strings,
limits (`MAJOR/MINOR_VERSION`, `MAX_ARRAY_TEXTURE_LAYERS`, `MAX_SAMPLES`,
vertex-stage SSBO/image/atomic counts, `MAX_TEXTURE_BUFFER_SIZE`,
`MAX_GEOMETRY_OUTPUT_VERTICES`, `MAX_TESS_GEN_LEVEL`, `MAX_VIEWPORTS`,
anisotropy, compute work group limits, ...; `-1` = the extension is not
exposed) and one line per extension (`gl-ext`, `egl-ext`,
`egl-client-ext`). `run-shim-gl.sh` diffs it against the baseline.

**GL baseline** (`baseline-gl.txt`, `baseline-gl/`): `caselists/gl-baseline.txt`
on a build of feat/integration-2 `cc29a809e8f` (in t70pro), `JOBS=4`,
`GROUP=250`; the one before it (feat/queries `b60cc8e`) is
`baseline-gl.old-b60cc8e/`. 19 552 cases
(`caselists/make-gl-caselists.sh`, deterministic):

- dEQP-GLES complete: info, draw (GLES2, GLES3), instanced, draw_indirect,
  draw_base_vertex, vertex_attribute_binding, rasterizer_discard,
  geometry_shading, tessellation, tessellation_geometry_interaction,
  primitive_bounding_box, android_extension_pack, compute, synchronization,
  occlusion_query, fence_sync, texture.format (all three),
  texture.compressed, GLES31 fbo, multisample groups, sample_shading,
  draw_buffers_indexed, blend_equation_advanced, shaders.framebuffer_fetch,
  pbo; samples of primitive_restart, vertex_arrays, transform_feedback,
  ssbo, image_load_store, atomic_counter, the other texture groups,
  copy_image, read_pixels, fbo, fragment_out, fragment_ops, shaders, ubo;
- **the API-only groups, whose results mean something on the shim**:
  state_query, negative_api, debug, implementation_limits, layout_binding,
  default_vertex_attrib complete; program_interface_query and uniform_api
  every 4th case, separate_shader every 2nd;
- KHR (glcts): KHR-GLES2, KHR-GLESEXT, KHR-NoContext, KHR-GLES32 complete
  (KHR-GLES32 is not run on a 3.1 driver), KHR-GLES3 and KHR-GLES31 every
  4th case, KHR-GLES2.texture_3d.filtering every 20th (its CPU reference
  images take 10-30 s per case).

| Pass | Fail | Skip | Warn | Flake | Crash | Timeout | Missing | not run |
|---|---|---|---|---|---|---|---|---|
| 7533 | 6783 | 3790 | 41 | 0 | 0 | 0 | 0 | 1405 (KHR-GLES32) |

- Fail: nothing executes. Pass: the API-only groups (state_query 2309 Pass /
  370 Skip, negative_api 560/560, debug 1502 / 115 Skip,
  implementation_limits 65/65, program_interface_query 782 / 406 Skip,
  uniform_api 613 Pass) and cases that agree with zeros. Warn/Flake:
  precision and readback cases computed from stale memory.
- Skip: everything of GLES 3.2 (geometry, tessellation, bounding box, AEP,
  cube map arrays, and their state/program-interface/debug cases),
  KHR-GLESEXT fragment shading rate, and a few others, listed in
  `baseline-gl.txt`; `gl-info.txt` has the extensions and limits.
- No crash in this cut. The order-dependent `shim:gpu-written-indirect`
  crash appears in other cuts (e.g. a glob run of draw_indirect with
  `PAN_GPU_ID=7212`).
- Two more runs of the same build and list: the same status for every
  case; a run against the baseline exits 0, worse-than-base 0, no
  extension/limit change. The same list in two other orders (`tac`,
  `shuf --random-source=<(yes)`) changes 148 and 134 statuses (Pass <->
  Fail and Fail <-> Warn readbacks of stale memory, no crash).
  `baseline-gl/unstable.txt` has those 209 cases and the 17 that flipped
  between identical runs of the feat/queries build, 223 in all
  (primitive_restart 57, KHR internalformat 57, separate_shader 50, ...).
  A glob run is cut differently from the baseline list, so compare a glob
  run of a branch with the same glob on the base (`BASE_RESULTS=`), as for
  Vulkan.

A GL baseline run takes 1 to 2 min (60-130 s in deqp-runner at
`JOBS=4`), against 12 min for the Vulkan baseline.

## Zink on PanVK on the shim

A build with Zink (`MESON_ARGS='-Dgallium-drivers=panfrost,zink'` at the
first `build.sh` call, e.g. `MESON_ARGS='-Dgallium-drivers=panfrost,zink'
$H/build.sh ~/src/mesa $W/build/t70pro-zink`) runs GL programs through
Zink on PanVK with `MESA_LOADER_DRIVER_OVERRIDE=zink` on top of
`shim-gl-env.sh`. Building Zink also builds the VA frontend, which adds one
warning the base build does not have (`VA_DISPLAY_ANDROID is deprecated`,
`src/gallium/frontends/va/context.c`).

```
H=~/src/mesa/t70/harness W=~/work/mesa-harness
$H/smoke-zink.sh $W/build/t70pro-zink                     # must end with "smoke-zink.sh: ALL OK"
$H/run-shim-zink.sh $W/build/t70pro-zink 'dEQP-GLES2.*,KHR-GLES2.*'
ES_OVERRIDE=3.2 GS_XFB=1 SKIP='.*(transform_feedback|tessellation).*' \
   $H/run-shim-zink.sh $W/build/t70pro-zink 'dEQP-GLES31.*'     # packages above the version Zink reaches
$H/run-shim-zink.sh --trace $W/build/t70pro-zink dEQP-GLES2.functional.draw.draw_arrays.points.single_attribute
```

- **smoke-zink.sh** `<builddir> [outdir]`: (1) `smoke/egl-info` for an ES
  and a desktop context, with PanVK's defaults and with
  `panvk_enable_gs_xfb=true`: the two version strings per setting, renderer
  must be Zink on PanVK; (2) `smoke/zink-req.py`: the same contexts forced
  to GL 4.6 / ES 3.2, compared with the requirements parsed out of
  `src/mesa/main/version.c`: per GL and GLES version the extension flags and
  limits Zink does not get on this PanVK, with the Vulkan feature behind
  each (`requirements-gsxfb-*.txt`); (3) `smoke/gl21-zink` (desktop GL 2.1
  compatibility scene: quads, polygons, polygon modes, user clip planes,
  stipples, smooth primitives, two-sided colours, alpha test, logic op,
  DrawPixels/Bitmap/CopyPixels, legacy formats and wrap modes, texgen,
  shadow compare, 1D/3D/cube/rectangle/array textures, BC1, occlusion query
  with conditional render, primitive restart, MSAA with alpha to coverage
  and alpha to one, double and BGRA attributes) on the system llvmpipe as
  reference and through Zink traced with `PANVK_DEBUG=trace`, pandecode
  checked, plus the Vulkan features Zink warns it has no fallback for;
  (4) `gles-smoke` (from `$W/bin/smoke`) through Zink once the ES context
  reaches 3.1.
  `PAN_SHIM_DRIVER_MINOR` (default 5) is the panfrost version the shim
  poses as: 1.1 has no GPU timestamp, so `ARB_timer_query` (GL 3.3) is
  missing there; the tablet's kernel has 1.6, which the shim cannot pose as
  (it does not answer the two parameters PanVK then requires).
- **run-shim-zink.sh**: `run-shim-gl.sh` for Zink (same binaries and
  options, `renderer_check` for Zink on PanVK, a reason per crash,
  `BASE_RESULTS=` to compare with another run). `ES_OVERRIDE=3.x` forces the
  context version so that the dEQP-GLES3/31 and KHR-GLES3x packages run
  before Zink reaches that version; it also forces Mesa's
  `EXT_transform_feedback` flag because dEQP resets the feedback bindings
  of every context. Under a forced version a crash only counts when its
  backtrace is in PanVK: cases that use what PanVK lacks die in Zink
  (`begin_vk_query_indexed` for primitives-generated queries without
  `VK_EXT_transform_feedback`) or in the test itself (it maps a feedback
  buffer that does not exist: `KHR-GLES31.core.vertex_attrib_binding.basic-input*`).
  `draw_indirect.random.*` can assert in `pipe_buffer_map_range` depending
  on the cases before it: Zink's primitive conversion reads the indirect
  command back from a buffer whose upload was a GPU copy that never ran.
- The version Mesa computes is not the whole truth: `version.c` does not
  ask for geometry shaders for GL 3.2, and Zink only warns ("Incorrect
  rendering will happen") about `fillModeNonSolid`, `alphaToOne`,
  `smoothLines` and the stippled line modes. The complete comparison with
  Zink's own profiles (`VP_ZINK_requirements.json`) is what
  `smoke/panvk-feature-audit.py` prints; the wave-2 run of it is
  `notes/wave2/dxvk-feature-audit-files/tables.md` (the
  `docs/panvk/dxvk-feature-audit.md` that feat/dxvk-feature-audit carried is
  not in t70pro).

## Tablet bundle: `~/out/panvk-device-tests`

Offline tests for a hardware round (117 MB without drivers, 173 MB
with the GL part; limit 300 MB): deqp-vk 1.4.7.1 +
data, deqp-runner, the Khronos loader (the tablet's `libvulkan.so.1` is the
libhybris wrapper around the blob), `pvk-tri` (clear / triangle / compute
with self-checks and PPM output), `pvk-smoke`, staged case lists (2 575
cases) and `run-on-device.sh <icd.json>` which logs every stage under
`/var/log/panvk-device-tests/<time>/`. README inside. GL part
(`make-device-bundle.sh --gl-only` refreshes just that): `glcts`
(dEQP-GLES2/3/31 and KHR-GLES* in one binary) + data, `gles-smoke`,
libglvnd, `caselists/gl/gl-smoke.txt` (587 cases) and `gl-main.txt` (the
GL baseline list), and the stages `gl-info`, `gl-smoke` (`gles-smoke
--strict`), `deqp-gl-smoke`, `deqp-gl`, which run when the driver folder
has a `gl/` (or with `--gl system` against the rootfs' Mesa 26.0.8). Mesa
CI runs gles2/3/31-main and gles2/3/31-khr-main on a G57 with no expected
failure, so every dEQP-GLES/KHR-GLES2/3/31 failure on the tablet is a
regression or a fault of the tablet.

The builder and the tablet rootfs are the same Ubuntu 26.04 arm64 (glibc
2.43-2ubuntu2.7, libstdc++ 16, libdrm 2.4.131 on both), so the builds of
build.sh run on the tablet as they are. To queue a build for a hardware
round:

```
$H/device-driver.sh $W/build/t70pro        # -> ~/out/panvk-device-tests/drivers/t70pro-<sha>/
GL=1 $H/device-driver.sh $W/build/t70pro   # with the GL driver: + gl/ (libgallium, libEGL_mesa, egl_vendor.json)
```

(strip-debug'ed `libvulkan_panfrost.so` + `panfrost_icd.json`, about
19 MB each, plus 27 MB for `gl/`; offscreen only since the builds of
build.sh have no window system). Keep the bundle under 300 MB: remove
superseded drivers of your own.

## Acceptance (per change)

1. `build.sh` ends with "0 distinct warning line(s)" or "all of them are
   also in the base build" on a build that recompiled your files, and every
   commit of the series builds.
2. `test.sh`: 14/14 on t70pro (more if you add tests).
3. `smoke.sh`: "smoke.sh: ALL OK" (v9 traced, v7 and v10 still fine).
4. `run-shim.sh <build> caselists/baseline.txt` exits 0 ("worse than the
   base build (0)"), and the dEQP groups of your feature, run by glob on
   your build, have no `DRIVER:` crash class.
5. `run-shim.sh --trace` on a few cases of your feature: "pandecode-check:
   clean", and every GPU-patched job shows up under "suppress-prefetch jobs".
6. Everything about pixels, results, faults, speed: write "to verify on
   device" and queue the driver with `device-driver.sh`.
7. A change that touches the gallium driver or code it shares (libpan,
   genxml, compiler, src/poly): `smoke-gl.sh` "ALL OK" (the llvmpipe
   reference included) and `run-shim-gl.sh <build> caselists/gl-baseline.txt`
   (default `JOBS=4`) exits 0: "worse than the base (0)", no new
   crashes/timeouts/missing results, "0 lost" extensions and limits (an
   added extension or raised limit is fine and must be in your result).
   Plus the dEQP-GLES and KHR groups of the feature by glob (compared with
   the same glob on the base) without a `DRIVER:` crash class;
   `run-shim-gl.sh --trace` on a few of its cases: "pandecode-check:
   clean"; and the GL driver queued with `GL=1 device-driver.sh`.

Checked on 2026-12-02 06:45 on the base build, after the Mac woke up: unit
tests 12/12, smoke ALL OK, glob / caselist / `--trace` modes of run-shim.sh,
`run-on-device.sh --quick` of the bundle against the shim (runs through;
clear/tri/compute report WRONG RESULT there, as they must).

## Rules of the house

- Never edit the harness scripts in place while anything is running (bash
  reads a script while executing it). If you need a variant, copy it into
  `~/scratch/<something>` and delete it when done.
- `~/src/mesa` is the one Mesa checkout: branch t70pro, no other branch, no
  worktree or clone kept beside it (a temporary copy in `~/src/wt/<name>`
  goes as soon as it has served), no build directory inside it. Do not touch
  other sessions' areas, or anything in `~/out` except
  `~/out/panvk-device-tests/drivers/<your driver>`.
- `~/work/mesa-harness/deqp` is build environment: keep it. Your own
  temporary files go in `~/scratch/<something>`, logs of jobs you start in
  the background in `~/logs`; delete them when done. `$W/runs` output is
  small but trace dumps are not: delete runs and traces you no longer need.
- Never put `LD_PRELOAD=...shim.so` in the environment of a build.
- No code from the proprietary blob; hardware facts only.

## Foundation APIs

Helper APIs that the feature work builds on, one subsection per foundation
branch. These branches are merged into t70pro and no longer exist (the tip
commits named in the headings are not in the t70pro history; their code
is). The builds (`build/base`, ...) and run directories (`runs/...`) named
below were in the old harness area and are gone; the numbers are the record
of those runs.

### jm-draw-core (branch `feat/jm-draw-core`, 7 commits on `panvk-v9`, tip `ec712ca2a23`)

No functional change, nothing new in the feature tables. Same jobs and
descriptors as the base (pandecode job histograms identical). Merged into
t70pro.

**1. Job queueing: `src/panfrost/vulkan/jm/panvk_cmd_jobs.h`** (v6/v7/v9; the
rules are in the comment at the top of the file, read it once)

| Call | Use |
|---|---|
| `panvk_jm_reserve_jobs(cmdbuf, n)` -> batch | Before queueing `n` jobs that depend on each other: starts a new batch if they do not fit under the 16-bit job index (max index `PANVK_JM_MAX_JOB_INDEX`). A split throws away FBD/TLS/tiler contexts of the batch, so reserve first, allocate after, and re-read `cmdbuf->cur_batch`. |
| `panvk_jm_add_job(batch, type, flags, dep1, dep2, &job)` -> index | The only way to put a job on `batch->vtc_jc` (does `pan_jc_add_job()` and the `batch->jobs` append). `flags`: `PANVK_JM_JOB_BARRIER`, `PANVK_JM_JOB_SUPPRESS_PREFETCH`. Asserts `dep2 == 0` for tiler-chain jobs (MALLOC_VERTEX): `pan_jc_add_job()` overwrites slot 2 with the previous tiler job. |
| `panvk_jm_last_job(batch)` -> index | Index of the job just queued by something that does not return it (a `panlib_*` precompiled kernel). |
| `panvk_jm_add_patched_job(batch, type, flags, patcher, dep2, &job)` | A job that an earlier job (the patcher) completes on the GPU. Puts the patcher in dependency slot 1 and asserts the Suppress Prefetch rule below. |
| `PANVK_JM_PATCHER_BARRIER` | Barrier argument for a `panlib_*` kernel that patches the job(s) queued after it. |
| `panvk_jm_cmd_predicate(cmdbuf)` -> `{addr, inverted}` | Predicate to hand to every patch kernel. Returns "none" today; conditional rendering only has to change this function for indirect draws and dispatches to be predicated. |

Rule for GPU-patched jobs (rule 4 in the header): the patcher has Suppress
Prefetch; the patched job is queued right after it and depends on it through
slot 1; if one patcher patches several jobs, every job from the patcher up to
the one before the last patched job also has Suppress Prefetch
(`panvk_jm_add_patched_job(..., PANVK_JM_JOB_SUPPRESS_PREFETCH, ...)` on all
but the last); the patcher always rewrites the job type
(`panlib_jm_job_set_enabled()`), never ORs it, because a batch can be
submitted twice. `struct panvk_batch::no_prefetch_from` tracks the trailing
run of Suppress Prefetch jobs so the assert can check this, but only if every
job of the chain goes through `panvk_jm_add_job()` (true on v9; the Bifrost
draw file still calls `pan_jc_add_job()` itself). **To verify on device:**
how far the Suppress Prefetch bit reaches (one job ahead or more) and that
FAUs/attribute descriptors patched by a job are seen by the jobs that depend
on it. `run-shim.sh --trace` counts "suppress-prefetch jobs": that is the
number of patchers (plus in-between jobs), not of patched jobs.

```c
struct panvk_batch *batch = panvk_jm_reserve_jobs(cmdbuf, 2);   /* before FBD/TLS */
...
panlib_my_patch_kernel_struct(&precomp_ctx, panlib_1d(1), PANVK_JM_PATCHER_BARRIER, args);
panvk_jm_add_patched_job(batch, MALI_JOB_TYPE_MALLOC_VERTEX, 0,
                         panvk_jm_last_job(batch), 0, &job);
```

**2. GPU side: `src/panfrost/libpan/jm_patch.h`** (OpenCL, include it from your `.cl`)

| Function | Use |
|---|---|
| `panlib_jm_predicate_pass(pred_addr, pred_inverted)` | 32-bit value at `pred_addr` != 0, inverted if asked (VK_EXT_conditional_rendering). Address 0 = always pass. |
| `panlib_jm_job_set_enabled(job, type, enabled)` | Rewrite the job type: `type` if enabled, Null if not. v6/v7/v9. |
| `panlib_patch_malloc_vertex_job(job, index_count, instance_count, vertex_offset, indices)` -> bool | v9. Type, PRIMITIVE (count, base vertex), INSTANCE_COUNT, INDICES (0 = leave). Returns false if it made a Null job (nothing to draw). |

Convention: **every kernel that patches a job ends its argument list with
`uint64_t pred_addr, uint32_t pred_inverted`** and starts with
`if (!panlib_jm_predicate_pass(...)) { panlib_jm_job_set_enabled(job, <type>, false); return; }`.
Already done for `panlib_draw_indirect_helper`,
`panlib_draw_indexed_indirect_helper` (v9) and `panlib_indirect_dispatch`
(v6/v7/v9, the gallium driver passes 0). Touching a `.cl` file costs about
20 s per architecture and recompiles the users of `libpan_shaders_vN.h`.

**3. Draw stages: `struct panvk_jm_draw` and three functions, declared in
`src/panfrost/vulkan/jm/panvk_cmd_buffer.h` (`PAN_ARCH >= 9`), implemented in
`jm/panvk_vX_cmd_draw_valhall.c`**

```c
struct panvk_jm_draw draw = {
   .info = { ... },        /* struct panvk_draw_info, as before */
   .max_emits = 1,         /* how many jm_draw_emit() calls follow (0 = 1) */
   .extra_jobs = 0,        /* jobs you queue yourself between prepare and finish */
};
if (!panvk_per_arch(jm_draw_prepare)(cmdbuf, &draw))    /* nothing to do, or error recorded */
   return;
/* your pre-raster jobs go here (cmdbuf->cur_batch, draw.tls, descriptors are ready) */
if (panvk_per_arch(jm_draw_emit)(cmdbuf, &draw) != VK_SUCCESS)
   return;
panvk_per_arch(jm_draw_finish)(cmdbuf, &draw);          /* dirty bits */
```

- `jm_draw_prepare()`: picks `draw.hw_vs` (through `get_hw_vs()`) and
  `draw.fs`, the layers (`view_mask`, `layer_count`, `hw_vs_uses_layer_id`),
  reserves `max_emits * 2 * layer_count + extra_jobs` job indices (may start a
  new batch), then FBD/tile size, TLS (`draw.tls`), descriptors, blend
  (`draw.blend`), ZSD (`draw.zsd`), sysvals, FS FAUs and the DCD
  (`draw.dcd`).
- `jm_draw_emit()`: per layer, hardware-VS FAUs, tiler context, MALLOC_VERTEX
  job, and for indirect draws the helper + `panvk_jm_add_patched_job()`. It
  may be called up to `max_emits` times with different `info.vertex`,
  `info.instance.count`, `info.index`, `info.indirect.buffer_dev_addr`
  (multi-draw); `info.prim`, `info.instance.base` and direct/indirect must
  stay the same. From the second call on it refreshes the draw-parameter
  sysvals and re-emits the vertex attribute descriptors if the previous
  indirect helper patched them. Only tested with a local "emit everything
  twice" hack on the shim.
- `draw.skip_raster` (set by prepare when `rasterizerDiscardEnable`): prepare
  skips FBD/blend/ZSD/FS FAUs/DCD and emit queues nothing. Today such a draw
  is dropped in prepare because `jm_draw_has_pre_raster_effects()` (static, in
  the draw file) returns false. **A feature whose effect survives rasterizer
  discard (transform feedback, statistics/primitives-generated queries,
  GS/tess kernels with side effects) must make that function return true**
  and queue its own jobs between prepare and emit.
- Hardware vertex stage: do not read `cmdbuf->state.gfx.vs` for what runs in
  the MALLOC_VERTEX job. Use `get_hw_vs(cmdbuf)` /
  `draw.hw_vs`, and in the draw file `get_hw_vs_desc_state()`,
  `hw_vs_push_uniforms_dirty()`, `hw_vs_push_uniforms_set_dirty()` (ported
  from CSF). `state.gfx.vs` stays the API vertex shader: it owns the vertex
  attributes (`prepare_vs_desc()`, the VS driver set) even when it runs as a
  compute job. `prepare_descs()` asserts that no GS/TCS/TES is bound: add
  your `prepare_{gs,tes,tcs}_desc()` there (see CSF) and remove the assert.
- Not here on purpose: no cross-draw caching of blend/ZSD/DCD (hw-hardening
  owns it; note that a `skip_raster` draw clears the dirty bits without
  building them), no change to the Bifrost draw file, no new job types.

Tested (2026-12-02, shim only): every commit built as it was
made, final tree rebuilt with all files of the series touched: 0 warnings;
`test.sh` 12/12; `smoke.sh` ALL OK (v9 traced: pandecode clean, 34
MALLOC_VERTEX / 20 compute / 2 not-started / 8 write-value / 24 fragment
jobs, 6 suppress-prefetch, same as the base; v7 and v10 OK);
`caselists/baseline.txt` (19 953 cases): Pass 931, Fail 6277, Skip 12571,
Crash 173, Timeout 1, 0 crashes that the base does not have, same 74
`DRIVER:` crashes as the base; the task groups by glob
(`draw.renderpass.{simple,indexed,indirect}_draw`, `.instanced`,
`multiview.masks`, `api.command_buffers`, 1 734 cases) give the same status
for every case on base and branch (35 Pass / 1153 Fail / 546 Skip, 0 Crash);
`run-shim.sh --trace` on 18 cases (13 submit jobs) incl. `record_many_draws_primary_2`
(262 144 draws, batch split at the job index limit) and
`many_indirect_draws_on_secondary`: clean, job histograms identical to the
base. As G52 (v7) the shared-file groups crash on the same 73 shim cases as
the base.

Two shim artefacts met on the way, not caused by the branch (same on the
base build): readbacks come from memory nothing ever wrote, so a few
Pass/Fail results depend on which cases ran before in the same deqp process.
`api.image_clearing...3d.linear.single_layer.b5g6r5_unorm_pack16_55x21x11_clamp_input`
is Pass in `baseline/` but Fail on the base too when the 305 image_clearing
cases of the list run alone, and `query_pool.occlusion_query.copy_reset_results_*`
flip the same way on v7. Treat a lone "Pass -> Fail" of a readback case in
"worse than the base build" with suspicion and rerun the case on a build of
the base with the same case list.

To verify on device (nothing here ran on hardware): reach of Suppress
Prefetch; indirect draws and dispatches (the kernels now check a predicate
address, always 0, and `panlib_indirect_dispatch` rewrites the job type
instead of OR-ing it, which also changes the gallium GLES path on v6/v7/v9);
a command buffer with indirect draws/dispatches submitted twice.

### jm-gpu-params (branch `feat/jm-gpu-params`, 8 commits on `feat/jm-draw-core`, tip `95eb4472729`)

GPU-side draw parameters on v9: one compute job (the helper) completes an
array of draws. No new feature bit: `multiDrawIndirect`, `drawIndirectCount`
and `maxDrawIndirectCount` are as on the base. Contains jm-draw-core;
merged into t70pro.

**1. The kernel: `panlib_draw_indirect_array_helper` (`src/panfrost/libpan/draw_helper.cl`, v9 only)**

Dispatch with `panlib_1d(number of draws)`, barrier `PANVK_JM_PATCHER_BARRIER`;
invocation `i` handles draw `i`. Generated binding:
`panlib_draw_indirect_array_helper_struct(&precomp_ctx, grid, barrier, args, indexed)`
with `struct panlib_draw_indirect_array_helper_args`; `indexed` (`indexed__2`
in the kernel) is the only specialisation.

| Argument | Meaning |
|---|---|
| `jobs`, `job_stride`, `jobs_per_draw` | Array of MALLOC_VERTEX jobs, `jobs_per_draw` consecutive jobs per draw (its layers/views). Each gets type, index count, base vertex, instance count and index address. `jobs_per_draw = 0`: only FAUs and attributes are patched (e.g. for a software vertex stage). |
| `cmds`, `cmd_stride` | Draw `i` reads `cmds + i * cmd_stride`: `VkDrawIndirectCommand`, or `VkDrawIndexedIndirectCommand` when `indexed`. Stride 0 = the same command for every draw. `struct poly_indirect_draw` has the same layout. |
| `draw_count_addr`, `max_draw_count`, `first_draw` | Draw `i` has draw index `first_draw + i`; it runs if that is `< max_draw_count` and `< *draw_count_addr` (address 0 = no count buffer). `first_draw` is for a draw call cut in several arrays. |
| `index_buffer`, `index_size_log2`, `index_range_el` | Indexed only. Index address = `index_buffer + (firstIndex << index_size_log2)`; `indexCount` is clamped to `index_range_el - firstIndex` (the range is the whole bound range, in indices). |
| `faus`, `fau_stride`, `faus_per_draw` | FAU blocks, `faus_per_draw` consecutive blocks per draw (1 if the layers share their push uniforms, `jobs_per_draw` if each layer has its own; 0 = none). |
| `first_vertex_offset`, `base_instance_offset`, `draw_id_offset` | Byte offsets of gl_BaseVertex / gl_BaseInstance / gl_DrawID in a FAU block, `PANLIB_JM_NO_SYSVAL` (`draw_helper.h`) if the shader does not read it. |
| `attribs`, `attribs_stride`, `instance_attribs`, `instance_attribs_mask` | One set of attribute descriptors per draw, `attribs_stride` apart (the VS driver set starts with them). For each attribute in the mask the offset word becomes `instance_attribs[i].offset + firstInstance * instance_attribs[i].stride` (`struct panlib_jm_instance_attrib`, table indexed by location). Mask 0 = nothing. |
| `pred_addr`, `pred_inverted` | Predicate, as in the other job patching kernels. |

A draw that fails the predicate, is beyond the draw count, or has a zero
index/instance count (after clamping) gets Null jobs, and its FAUs and
attributes are not touched. Everything is written, nothing accumulated: the
helper is safe when the batch is submitted again. The two single-draw kernels
`panlib_draw_indirect_helper` / `panlib_draw_indexed_indirect_helper` are gone.

Pieces in `src/panfrost/libpan/jm_patch.h` for your own kernels (v9):
`panlib_jm_draw_count(count_addr, max)`, `panlib_jm_write_sysval(fau_block,
offset, value)`, `panlib_jm_patch_instance_attribs(attribs, infos, mask,
first_instance)`, next to `panlib_patch_malloc_vertex_job()` from jm-draw-core.

**2. CPU side**

`src/panfrost/vulkan/jm/panvk_cmd_jobs.h` (rule 5 in the header comment):

| Call | Use |
|---|---|
| `panvk_jm_add_patched_job_array(batch, type, patcher, &jobs, stride, count)` | Queue an array of jobs patched by one patcher: dependency slot 1 = patcher, Suppress Prefetch on all but the last (rule 4b). Allocate with `panvk_cmd_alloc_desc_array()`, fill, dispatch the patcher, then call this. |
| `panvk_jm_draws_per_helper(jobs_per_draw)` | How many draws to give one helper: `min(PANVK_JM_MAX_DRAWS_PER_HELPER = 256, what fits in an empty job chain with the helper)`. |

`struct panvk_jm_draw` (`jm/panvk_cmd_buffer.h`):

- An indirect draw is now an **array**: `info.indirect.draw_count` draws,
  `info.indirect.stride` apart, starting at `info.indirect.buffer_dev_addr`;
  `info.indirect.count_buffer_dev_addr` is honoured; `info.index` gives the
  index buffer (`buffer_dev_addr`, `buffer_size`, `index_size`,
  `restart_enable`; `offset` must be 0). Set `vertex.count = instance.count = 1`.
- New `first_draw`: index of the array's first draw in its draw call
  (gl_DrawID base, compared with the count buffer).
- New `indirect_dep`: index of the job of this batch that writes the
  commands, 0 if none (see "Generated draws").
- `jm_draw_prepare()` reserves `max_emits * (1 + draw_count * layer_count) +
  extra_jobs` job indices for an indirect draw (`max_emits * layer_count +
  extra_jobs` for a direct one). One array must fit in a chain:
  at most `panvk_jm_draws_per_helper(layer count)` draws per prepare.
  `panvk_cmd_draw_indirect()` (static, in the draw file) shows how to cut a
  draw call in arrays.
- `jm_draw_emit()` for an indirect draw queues: helper (Suppress Prefetch),
  then `draw_count * layer_count` MALLOC_VERTEX jobs in `[draw][layer]` order.
  FAUs: one block per draw, or per draw and layer when the hardware VS reads
  the layer (`prepare_indirect_hw_vs_faus()`: repeat count of
  `cmd_prepare_gfx_push_uniforms()`, the CPU writes `layer_id` in each block).
  Attributes: if per-instance attributes depend on the base instance, the VS
  driver set and resource table are repeated per draw
  (`gfx.vs.desc_repeat_count`, as on CSF); draw `i` uses
  `res_table + i * panvk_shader_res_table_count() * pan_size(RESOURCE)`.
- `instance_attrib_strides` became `instance_attribs` (table of
  `struct panlib_jm_instance_attrib`).

Generated draws (geometry/tessellation through `src/poly`): hand
`jm_draw_emit()` the same thing CSF's `launch_gs()` returns for an indirect
draw:

```c
struct panvk_jm_draw draw = {
   .info = {
      .index.buffer_dev_addr = dev->poly_heap.buffer->addr.dev,   /* only if poly_gs_indexed() */
      .index.buffer_size = dev->poly_heap.buffer->bo->size,
      .index.index_size = poly_gs_index_size(shape),
      .index.restart_enable = true,
      .vertex.count = 1,
      .instance.count = 1,
      .indirect.buffer_dev_addr = gp_addr + offsetof(struct poly_geometry_params, draw),
      .indirect.draw_count = 1,
      .prim = gs_info.mode,
   },
   .extra_jobs = /* your compute jobs */,
};
/* jm_draw_prepare(); queue your jobs; */
draw.indirect_dep = panvk_jm_last_job(cmdbuf->cur_batch);   /* the job that wrote the command */
/* jm_draw_emit(); jm_draw_finish(); */
```

The job that writes `poly_geometry_params::draw` must be done before the helper
reads it: put its index in `draw.indirect_dep` (new field, read by
`jm_draw_emit()`, so it can be set after `jm_draw_prepare()` once your job is
queued); the helper then depends on it through slot 1. API indirect draws
leave it at 0: nothing inside a render pass batch writes their buffer. With a GS/TES bound the
helper does not patch the vertex attributes (`gpu_patches_instance_attribs()`):
the MALLOC_VERTEX jobs do not read them. The API vertex shader running as a
compute job needs the base instance in its attributes: dispatch the helper
yourself with `jobs_per_draw = 0` on the application's command.

gl_DrawID on v9 is a sysval now (`vs.draw_id`, `panvk_shader.h`): 0 for
direct draws, written by the helper for indirect ones. VK_EXT_multi_draw
would set it with `set_gfx_sysval()` per draw.

Index robustness: direct `vkCmdDrawIndexed()` clamps `indexCount` on the CPU
(`clamp_index_count()`), indirect draws in the helper. A null index buffer
(maintenance6) is replaced by zeroed 8-bit indices: as many as the draw needs
for direct draws, `PANVK_JM_NULL_INDEX_COUNT` (4096) for indirect ones.

**What the mdi task still has to do** (the plumbing above already takes
several draws and a count buffer): expose `multiDrawIndirect`,
`drawIndirectCount`, `KHR_draw_indirect_count`, `maxDrawIndirectCount`;
add `CmdDrawIndirectCount` / `CmdDrawIndexedIndirectCount` on v9. The local
patch I tested with does exactly that:
`foundation/jm-gpu-params-mdi-test.diff` of this folder (`git apply`; not committed, not
reviewed as a final change). Open points: memory per draw (each of the
`maxDrawCount` draws costs a 384-byte job per layer + FAUs whether it is used
or not), and whether 256 draws per helper is a good chunk on hardware.

**Conditional rendering**: indirect draws only need
`panvk_jm_cmd_predicate()` to return the predicate; direct draws are not
patched by anything today.

**3. Tested (2026-12-02, shim only)**

- Build: every commit built as it was made (the tree of `892bed486dd` was
  compile-checked afterwards); final tree rebuilt with every file of the
  series touched: 0 warnings. `libpan_shaders_v6.c`/`_v7.c` are identical to
  jm-draw-core's (the Bifrost kernels did not change); v10+ SPIR-V identical.
- `test.sh` 12/12. `smoke.sh` ALL OK (v9 traced: pandecode clean, 34
  MALLOC_VERTEX / 20 compute / 2 not-started / 8 write-value / 24 fragment
  jobs, 6 suppress-prefetch, as before; v7 and v10 OK).
- Task groups by glob (`draw.renderpass.indirect_draw`, `.indirect_instanced`,
  `.vertex_attribute_divisor`, `.shader_draw_parameters`, `.indexed_draw`,
  `multiview.draw_indirect`, `multiview.draw_indirect_indexed`,
  `robustness.index_access`; 960 cases): Pass 2, Fail 358, Skip 600, Crash 0,
  the same status for every case as on `build/base`
  (`runs/jm-gpu-params-groups`). As G52 (v7) and G610 (v10),
  `indirect_draw` + `shader_draw_parameters` + `multiview.draw_indirect` (404
  cases) give the same status for every case as the base.
- `run-shim.sh --trace` on 12 cases (indirect, indexed indirect with
  firstInstance and per-instance attributes, indirect data from compute, null
  index buffer direct and indirect, multiview indirect with 1/4/6 views,
  gl_BaseVertex/gl_BaseInstance): all "pandecode-check: clean"; 31 helpers,
  each a Suppress Prefetch compute job followed by its draw's MALLOC_VERTEX
  jobs (55 in total), every one with dependency 1 = its helper. One dump kept
  in `runs/jm-gpu-params-trace`.
- With `foundation/jm-gpu-params-mdi-test.diff` applied locally (not
  committed): the indirect, multiview, shader_draw_parameters and robustness
  groups plus the indirect `multi_draw` cases, 757 cases: 611 execute (146
  Skip), Crash 0; traces of multi-draw, count-buffer and multiview
  multi-draw cases clean (one helper, `draws x views` jobs). With
  `PANVK_JM_MAX_DRAWS_PER_HELPER` forced to 1 on top: 412 cases, Crash 0, one
  helper per draw in the dumps (the split of a draw call in arrays).
  `indirect_dep` checked by pointing it at the previous job for every draw:
  the helpers carry the dependency.
- `caselists/baseline.txt` (19 953 cases, `runs/jm-gpu-params-baseline`):
  Pass 931, Fail 6261, Skip 12571, Crash 189, Timeout 1; the same 74
  `DRIVER:` crashes as the base. **run-shim.sh exits 1 on this branch and on
  everything built on it**: 16 `fragment_operations.occlusion_query` cases
  are Crash here and Fail in `baseline/` (`new-crashes.txt`), all of class
  `shim:query-never-available`. That is the shim artefact of the table above,
  not a driver change: run alone, all 64 cases of that group Crash on
  `build/base` and on this build alike (the base's 6 Crash / 43 Fail / 15
  Pass in the full list comes from stale memory left by the cases that ran
  before in the same process, and this branch allocates differently for
  indirect draws); the trace of one of them has the same jobs on both builds.
  Same story for the one "Pass -> Fail"
  (`glsl.texture_functions.textureprojoffset_pcoffset.clamp_to_border.usampler1d_vec4_vertex`):
  it Fails on the base too when its group runs alone. Branches built on this
  one were compared with `runs/jm-gpu-params-baseline/deqp-runner/results.csv`
  (gone with the old area) or ignored those 16.

**To verify on device** (nothing ran on hardware):

- Suppress Prefetch on MALLOC_VERTEX jobs. Before this branch only compute
  jobs carried the bit; now the jobs of an array between the helper and the
  last job do (rule 4b). If the hardware misbehaves with the bit on a tiler
  job, the first thing to try is `jobs_per_draw` helpers again (one array per
  layer).
- That all `jobs_per_draw * draws` jobs see the helper's writes (how far
  Suppress Prefetch reaches is still unknown, see jm-draw-core).
- Indirect draws: counts, base vertex, `firstInstance` with per-instance
  attributes and divisors, gl_BaseVertex/gl_BaseInstance/gl_DrawID, multiview
  (one helper, one job per view), draws with zero counts (Null jobs in the
  tiler chain), a command buffer with indirect draws submitted twice.
- Index clamp: an indexed draw (direct and indirect) that asks for more
  indices than are bound must not fault; null index buffer draws.
- The helper with many invocations (task split of a `KERNEL(1)` compute job
  with hundreds of workgroups) once MDI is exposed.

### jm-poly-chain (branch `feat/jm-poly-chain`, 12 commits on `feat/jm-gpu-params`, tip `fd62d8f3261`)

Compute jobs inside render batches and the src/poly job chain on v9: geometry
shaders run (direct draws with static and dynamic output, single indirect
draws, indexed draws with primitive restart, gl_Layer). Contains jm-draw-core
and jm-gpu-params; merged into t70pro.

**Feature bits:** `geometryShader` and `shaderTessellationAndGeometryPointSize`
now follow the driconf `panvk_enable_gs_xfb` on v9 (default **off**, as
upstream on CSF). Run GS tests with `panvk_enable_gs_xfb=true` in the
environment (`export` it before `run-shim.sh`). Nothing else is exposed.

**1. Compute jobs in a render batch: `src/panfrost/vulkan/jm/panvk_cmd_poly.h`** (v9 only; implementation in `jm/panvk_vX_cmd_draw_poly.c`)

| Call | Use |
|---|---|
| `panvk_jm_fill_compute_job(phys_dev, &info, job.cpu)` (`jm/panvk_cmd_jobs.h`) | The one place that packs a v9 COMPUTE job PAYLOAD (dispatch, precompiled kernels and render-batch jobs all use it). `struct panvk_jm_compute_job_info`: `shader`, `wg_count`, `gpu_wg_count` (counts left to a patcher: packed as 1x1x1 with the conservative task split), `res_table`, `tsd`, `fau`, `fau_count`. |
| `panvk_per_arch(jm_prepare_gfx_cs)(cmdbuf, &info, &job)` | Allocate + fill a COMPUTE job that runs a compute variant of a graphics stage (`info.cs` + `info.desc` = `&cmdbuf->state.gfx.{vs,gs,tcs,tes}.desc`) with graphics sysvals as FAUs (`info.push_uniforms = 0` = fresh copy) on the batch's local storage descriptor. Does **not** queue it: queue with `panvk_jm_add_job()` / `panvk_jm_add_patched_job()` (or the chain helper below). Call between `jm_draw_prepare()` and `jm_draw_finish()` and count the job in `panvk_jm_draw::extra_jobs`. |
| `panvk_per_arch(jm_launch_gfx_cs)(cmdbuf, &info, dep)` -> job index | Prepare + queue, waiting for job `dep` (slot 2). Only for jobs whose size the CPU knows. |
| `panvk_per_arch(jm_poly_prepare_descs)(cmdbuf)` | Driver set + resource table of TCS/TES/GS (called by `prepare_descs()` of the draw file; nothing to do for a new stage that reuses those states). |
| `panlib_jm_patch_compute_job(job, x, y, z)` / `panlib_jm_set_workgroup_count()` (`libpan/jm_patch.h`, OpenCL) | GPU side of `gpu_wg_count`: final job type (Null if a count is 0) and workgroup counts. |

`cmd_dispatch_prepare_tls()` now keeps the **maximum** WLS size and instance
count of a batch (it used to overwrite them: an indirect dispatch of a shader
with shared variables lost its workgroup storage to the patch kernel queued
after it; v6/v7 get the fix too).

**2. The poly chain: `panvk_per_arch(jm_poly_draw)(cmdbuf, &info, first_draw)`**

Called by `panvk_cmd_draw()` in the draw file whenever
`panvk_jm_poly_needed(cmdbuf)` (a GS is bound). `info` is the application's
draw: direct, or one indirect draw (no count buffer). Job chain, in queueing
order (the top of `panvk_cmd_poly.h` has the full picture):

```
direct:    SW VS (d2 = prev) -> [slot: GS count/prefix sum/pre] -> GS main (d2 = SW VS)
           -> MALLOC_VERTEX per layer (d1 = GS main)
GPU-sized: [heap init WRITE_VALUE] -> [unroll restart] -> [VS params helper]
           -> setup panlib_gs_setup_indirect_jm (SP) -> [slot: tess]
           -> SW VS (SP, d1 = setup) -> [slot: GS count/prefix sum/pre]
           -> GS main (d1 = setup, d2 = SW VS)
           -> draw helper (SP, d1 = GS main) -> MALLOC_VERTEX per layer (d1 = helper)
```

"GPU-sized" (`chain.gpu_params`) = the application's draw is indirect, or it
is indexed with primitive restart enabled (unrolled on the GPU first, as on
CSF). The stages are a table of functions in `jm_poly_draw()`:
`poly_stage_heap_init`, `poly_stage_unroll_restart`, `poly_stage_vs_params`,
`poly_stage_setup_indirect`, `poly_stage_sw_vs`, `poly_stage_gs_main`, then
`poly_stage_draw` (= `jm_draw_emit()` with the generated draw). **To add a
stage: write `static VkResult poly_stage_x(cmdbuf, chain)` that returns
`VK_SUCCESS` early when not needed, and add it to the table at its slot.**
Inside a stage use, with `struct panvk_jm_poly_chain *chain`:

| Helper | Use |
|---|---|
| `panvk_jm_poly_add_compute_job(cmdbuf, chain, &job, patched)` | Queue a job made by `jm_prepare_gfx_cs()`: waits for `chain->last_job` (slot 2), or for the setup job (slot 1) if `patched` (it was prepared with `gpu_wg_count` and the setup kernel knows its address). Sets Suppress Prefetch while setup-patched jobs are still to come (rule 4b). |
| `panvk_jm_poly_kernel_grid(chain, n)`, `panvk_jm_poly_kernel_barrier(chain)`, then `panvk_jm_poly_job_queued(cmdbuf, chain)` | Same for a `panlib_*` precompiled kernel: `panlib_x_struct(&ctx, grid, barrier, args); panvk_jm_poly_job_queued(...)`. |
| `chain->api` / `chain->ia` / `chain->draw` | Application's draw / the draw input assembly works from (the unrolled one after `unroll_restart`) / the `struct panvk_jm_draw` that gets rasterized. |
| `chain->setup_job`, `patched_jobs_left`, `vs_job`, `gs_job` | The patcher and what it patches. A new job whose size comes from the GPU must be prepared in or before `poly_stage_setup_indirect()`, be given to the kernel (new argument of `panlib_gs_setup_indirect_jm`, `libpan/geometry.cl`), and bump `patched_jobs_left`. |
| `cmdbuf->state.gfx.poly.{vp,gp,vp_addr,gp_addr}` | CPU copy and GPU address of `struct poly_vertex_params` / `poly_geometry_params` (uploaded by `poly_prepare_params()` before `jm_draw_prepare()`, so they are in the sysvals). |
| `PANVK_JM_POLY_MAX_PRE_RASTER_JOBS` (16) | Job indices reserved per chain in front of the draw; today's longest chain has 6. Asserted. |

`struct panvk_batch::poly`: `last_job` (chains of a batch wait for each
other), `heap_ready`, `heap_draws`. The poly heap (128 MiB, alloc on fault) is
reset by a WRITE_VALUE job in front of the first chain of **each batch** that
uses it (only GPU-sized chains do), and the batch is split after
`PANVK_JM_POLY_MAX_HEAP_DRAWS_PER_BATCH` (1024) such draws.

**3. Changes to `struct panvk_jm_draw`** (jm-draw-core / jm-gpu-params API)

- New `api_info`: set it when `info` is a generated draw. The API vertex
  shader's attributes (base instance), the draw sysvals
  (`cmd_prepare_draw_sysvals()`), the instance attribute table and "is the
  draw indirect" for all of those then come from `*api_info`; the draw's own
  helper leaves the attribute descriptors alone
  (`hw_vs_attribs_gpu_patched()`). One `jm_draw_emit()` per prepare then.
- `indirect_dep` is now honoured by **direct** draws too: each MALLOC_VERTEX
  job depends on it through slot 1.
- `shader_sysval_fau_offset(shader, name)` moved to `jm/panvk_cmd_jobs.h`.
- `panvk_lower_sysvals()`: gl_DrawID may be read by the compute variant of a
  vertex shader (the assert only allowed the vertex stage).
- `lower_layer_writes()` (`panvk_vX_shader.c`, JM): for a geometry shader the
  layer filter is applied before every `EmitVertex()`, so a GS that writes
  gl_Layer is replayed per layer like a VS (before: everything on layer 0).

**4. What the next tasks have to do**

- gs: `VkDraw*IndirectCount` / count buffers (asserted in
  `poly_chain_init()`; the setup kernel takes the predicate but no count);
  several indirect draws are taken one chain at a time (5 to 7 jobs each);
  multiview (`multiviewGeometryShader` is off, asserted).
- xfb / queries: the count and pre-GS variants and the prefix sum go in the
  slot between `poly_stage_sw_vs` and `poly_stage_gs_main`
  (`gp->count_buffer_stride` is not set, as on CSF); make
  `jm_draw_has_pre_raster_effects()` return true so that draws with
  rasterizer discard are kept (they are dropped in `jm_draw_prepare()` today,
  before any stage runs); with gl_Layer the main variant also carries the
  layer filter (it only matters once positions are captured).
- tess: slot after `poly_stage_setup_indirect`; `get_hw_vs()` still has
  `UNREACHABLE` for TES; `vs_outputs` of the setup kernel must become the TES
  mask.
- Possible saving, not done: let the setup kernel patch the MALLOC_VERTEX
  jobs itself when no prefix sum is needed (one job less per indirect draw).
  It needs the jobs allocated before the setup kernel is dispatched and a
  long run of Suppress Prefetch jobs between patcher and draw; left until the
  reach of Suppress Prefetch is known from hardware.

**5. Tested (2026-12-02, shim only)**

- Build: each of the 12 commits builds on its own (checked one by one);
  final tree rebuilt with every file of the series touched: 0 warnings.
  `test.sh` 12/12. `smoke.sh` ALL OK (v9 traced: same job histogram as the
  base, 34 MALLOC_VERTEX / 20 compute / 2 not-started / 8 write-value / 24
  fragment, 6 suppress-prefetch; v7, v10 OK).
- Default options (GS off): `draw.renderpass.indirect_draw.*`,
  `compute.pipeline.basic.*`, `geometry.*` (653 cases): same status for every
  case as `build/base` (3 Pass / 155 Fail / 495 Skip, 0 Crash). As G52 (v7),
  indirect_draw + compute.pipeline.basic (453 cases): same status for every
  case as the base. `caselists/baseline.txt` (19 953 cases,
  `runs/jm-poly-chain-baseline`): Pass 931, Fail 6261, Skip 12571, Crash 189,
  Timeout 1, **the same status for every case as
  `runs/jm-gpu-params-baseline`** (so run-shim.sh still exits 1 on the 16
  occlusion-query shim artefacts described there), same 74 `DRIVER:` crashes
  as the base.
- `panvk_enable_gs_xfb=true`: `dEQP-VK.geometry.*` 200 cases: 189 execute
  (Fail by construction), 11 Skip, **0 Crash** (`runs/jm-poly-chain-gs`).
  `caselists/baseline.txt` with the option on
  (`runs/jm-poly-chain-baseline-gs`): Pass 919, Fail 6675, Skip 12170, Crash
  188, Timeout 1; 401 cases that were skipped now execute (geometry 189,
  draw.renderpass 108, binding_model.shader_access 41, renderpasses 41,
  clipping 16, ...), and the `DRIVER:` crashes are the same 74 as with the
  option off (the other differences are the occlusion/readback shim
  artefacts that move with shard order).
  `run-shim.sh --trace` on 14 geometry cases (static/dynamic output,
  instancing, adjacency, fans, restart, point size, layered cube): all
  "pandecode-check: clean".
- `foundation/jm-poly-chain-gs-test/` (`pvk-gs.c` + shaders + `run.sh
  <builddir> [gpu id] [extra heap draws]`, which builds `pvk-gs` into
  `$W/bin/foundation/jm-poly-chain-gs-test`; `awk -f chain.awk <dump>` prints
  one line per job with its dependencies): 2 GS pipelines x 9 kinds of draw
  (direct, instanced with firstInstance, indexed, indexed strip with restart,
  indexed indirect with restart, list with restart, indirect, indexed
  indirect, empty indirect command), GS -> no GS -> GS, gl_Layer GS on 2
  layers, rasterizer discard, submitted twice: OK and pandecode clean on v9
  (164 compute / 50 MALLOC_VERTEX / 2 write-value jobs, 80 Suppress Prefetch),
  also OK as G610 (v10, CSF). With 1100 extra heap draws the batch is split
  once and the second batch starts with its own heap reset.

**6. To verify on device** (nothing ran on hardware)

- That the hardware vertex stage and the tiler see what a compute job of the
  same chain wrote (vertex outputs, parameters, 32-bit and 8-bit index
  buffers), i.e. ordering and cache behaviour between COMPUTE and
  MALLOC_VERTEX jobs of one chain.
- Page faults of compute jobs on the alloc-on-fault poly heap (so far only
  the tiler heap grows on fault on this GPU with panfrost).
- Workgroup merging of the 1x1x1 workgroups of the SW VS / GS jobs, and the
  task split of GPU-sized jobs.
- The run of Suppress Prefetch jobs setup -> SW VS -> GS main: the GS job is
  patched from two jobs back.
- `panlib_unroll_restart` on v9 (16 lanes, subgroup ballots).
- gl_Layer through a GS (replay per layer + position filter).
- A command buffer with GPU-sized GS draws submitted twice (heap reset, job
  types rewritten).
- Heap exhaustion: a kernel that runs out of the 128 MiB heap aborts.
- Vertex attribute fetches from a COMPUTE job (the SW VS reads the API
  vertex attributes with the vertex/instance ids it computes): non-zero
  firstVertex / vertexOffset, instancing with divisors, firstInstance. A v9
  COMPUTE job has no attribute offset field (CSF sets its register to 0).

Upstream notes (seen while porting, CSF not touched): `launch_gs()` points an
indirect draw with `POLY_GS_SHAPE_STATIC_INDEXED` at the heap instead of the
uploaded topology; `prepare_poly()` passes the whole index range for a direct
draw with a non-zero firstIndex; `cmd_dispatch_shader()` tests the *compute*
sysval `num_work_groups` on shaders that use graphics sysvals;
`CmdPushConstants2` does not dirty `GS_PUSH_UNIFORMS` (the JM chain dirties it
for every GS draw). The repository's `AGENTS.md` asks that src/panfrost and
src/poly are not changed by LLMs (docs/drivers/panfrost.rst): this series
lives in the fork only, its commits carry `Generated-by: LLM`, and it cannot
go upstream as it is.
