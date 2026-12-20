# Recovery

This repository is the drm-shim test harness for the panfrost GL and PanVK
work on Valhall v9 (Mali-G57, Job Manager) on the builder VM
(`orb -m builder -u builder`). `README.md` describes how it is used. This
repository holds the scripts, the documents, the case lists, the baselines
and the sources of the test programs. What the scripts make lives in
`~/work/mesa-harness` (`MESA_HARNESS_WORK` moves it): build environment that
the steps below make again.

`shader-corpus/` holds shader sets for `pan-shaderdb` that are kept outside
the Mesa tree (see `shader-corpus/qt/README.md`).

## Restoring the harness

1. The harness is `t70/harness` of the Mesa checkout `~/src/mesa` (step 2) and comes back with it. The scripts find each
   other relative to their own directory.
2. The Mesa tree is `~/src/mesa`, the one checkout, branch `t70pro` of
   `https://github.com/t70-pro-multi-os/mesa.git`:

       git clone -b t70pro https://github.com/t70-pro-multi-os/mesa.git ~/src/mesa

   The earlier branches (`panvk-v9` and the `feat/*` branches of the
   feature work) are merged into t70pro; there is no other branch or
   worktree to restore.
3. Distribution packages (Ubuntu, arm64):
   - Mesa's build dependencies (`apt-get build-dep mesa` with source
     entries enabled), plus meson, ninja-build, gcc and g++, rustc, cargo
     and bindgen (Kraid), clang-21, llvm-21-dev, libclc-21-dev and
     libllvmspirvlib-21-dev (`-Dllvm=enabled -Dmesa-clc=enabled`), and
     ccache;
   - cmake and python3 for VK-GL-CTS;
   - glslang-tools, libvulkan-dev, libegl-dev and libgles-dev for the test
     programs, and vulkan-tools for `vulkaninfo`.

   `build.sh` also needs unprivileged user and mount namespaces with
   overlayfs (`unshare --user --map-root-user --mount`, which the OrbStack
   kernel allows), and the network at the first `meson setup` of a build
   directory: meson downloads the Rust crates of Kraid then.
4. deqp-runner 0.24.0 into `~/.cargo/bin`, where the run scripts look:

       cargo install deqp-runner --version 0.24.0 --locked

5. VK-GL-CTS 1.4.7.1: `build-cts.sh` (dEQP-VK), then `build-cts-gles.sh`
   (dEQP-GLES2/3/31 and the KHR-GLES conformance suites). Both build into
   `~/work/mesa-harness/deqp`, or into `DEQP_DIR` if it is set. The case
   lists in `caselists/` are already made; `caselists/make-caselists.sh` and
   `caselists/make-gl-caselists.sh` only matter to change them.
6. Mesa builds: `build.sh ~/src/mesa ~/work/mesa-harness/build/<name>` sets
   up meson on first use. `build.sh` creates `build/`, `ccache/` and
   `locks/` of `~/work/mesa-harness`; the run and smoke scripts create
   `runs/` and the per-run directories.
7. `logs/base-warnings.txt` is the warning list of the reference build,
   which `build.sh` compares every build with. For a new reference, build it
   in a fresh build directory and copy the warning lines of that first full
   build (`<builddir>/build-last-warnings.txt`) to it.
8. Test programs are built into `~/work/mesa-harness/bin`: `smoke.sh`,
   `smoke-gl.sh` and `smoke-zink.sh` build theirs on first use
   (`smoke/build.sh`, `smoke/build-gl.sh`, into `bin/smoke`).
   `hw-hardening/build.sh` builds the hardening programs into
   `bin/hw-hardening` (`pan-params` needs the uAPI headers of a Mesa tree:
   `MESA_SRC`, default `~/src/mesa`). `foundation/jm-poly-chain-gs-test/run.sh`
   builds `pvk-gs`, `perf-batch/check-gl-query-order.sh` builds
   `gl-query-order`, and the `build.sh` scripts of `notes/wave2/*-test/`
   build theirs, each into `bin/<its directory>` (for example
   `bin/notes/wave2/tess-xfb-test`).

## Baselines

- `baseline.txt` and `baseline/`: dEQP-VK on the shim for the reference
  build named in `baseline.txt`; `baseline.old-f68fa3c/` is the one before.
- `baseline-gl.txt` and `baseline-gl/`: the same for GLES;
  `baseline-gl.old-b60cc8e/` is the one before.
- `README.md`, "Baseline of the reference build", says how to make a new
  one.

## What lives outside this folder

| Path | What | How it comes back |
| --- | --- | --- |
| `~/src/mesa` | the rest of the Mesa checkout (this folder is in it), branch t70pro, about 4 GB | Step 2 |
| `~/work/mesa-harness/build/<name>` | Mesa build directories, each with the Rust crates meson unpacked in `subprojects-overlay/` | Step 6 |
| `~/work/mesa-harness/ccache` | compiler cache | Step 6 |
| `~/work/mesa-harness/runs` | output of the run and smoke scripts | the scripts |
| `~/work/mesa-harness/locks` | build and shim slot lock files | `build.sh`, the run scripts |
| `~/work/mesa-harness/bin` | compiled test programs, the SPIR-V they read and the SPIR-V headers they include | Step 8 |
| `~/work/mesa-harness/deqp` | VK-GL-CTS source, builds and master case lists | Step 5 |

The review notes under `notes/` keep the summaries of their runs; the raw
dEQP and build output of those runs was not kept (rerun the case lists
named in the notes).

Captures of the vendor driver, kbase recordings, binaries derived from the
vendor driver and their disassembly never go into this folder. Neither
do programs, libraries, object files or SPIR-V binaries: the test programs
and their SPIR-V are built into `~/work/mesa-harness/bin`.
