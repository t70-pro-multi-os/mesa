# hw-hardening: tools for the first hardware round (feat/hw-hardening, merged into t70pro)

Everything here runs on the drm-shim (see ../README.md) unless it says
otherwise. `build.sh [outdir]` builds the programs into
`~/work/mesa-harness/bin/hw-hardening`, where the scripts here look for them.

| File | What |
|---|---|
| `compare-idvs.sh <build> <out>` | The draws of `idvs/cases.txt` (no varying, vec4, vec4+vec2+flat int, 3 vec4 + float, mediump, points with/without gl_PointSize, lines, an output the FS does not read) through the panfrost gallium driver (`gl-idvs`) and PanVK (`pvk-idvs`) of one build, both under pandecode. Prints per case the MALLOC_VERTEX fields that decide the vertex packet layout (Draw mode, Point size array format, Secondary Shader, Allocation strides, Primitive Size), the vertex packet attribute descriptors, what the varying shader stores and what the fragment shader loads, side by side, and checks the layout rules on both sides. |
| `check-layers.awk` | `awk -f check-layers.awk <dumps>`: per batch, one single-layer tiler context per layer/view, every FBD selects primitive list 0 of a context no other FBD uses, distinct frame arguments, every MALLOC_VERTEX job feeds a context an FBD reads. |
| `debug-switches.sh <build> <out> [prog args]` | Runs a program (default `pvk-smoke` of `~/work/mesa-harness/bin/smoke`, built by `../smoke/build.sh`) under pandecode once per set of PANVK_DEBUG job ordering switches (`jm_no_prefetch`, `jm_flush`, `jm_split`), checks the dumps and prints the job histograms. |
| `chain.awk` | `awk -f chain.awk <dumps>`: one line per job: index, type, barrier, Suppress Prefetch, dependencies. |
| `compare-traces.sh <build A> <build B> <out> <case list>` | Traces the same dEQP cases on two builds and diffs the dumps with GPU addresses left out (descriptor contents, FAU values, job fields). |
| `pvk-resubmit` | One command buffer (indirect draw with firstInstance and a per-instance attribute, indexed indirect draw, direct draw, indirect dispatch, image readback) submitted three times; checks the coverage of 8 columns and 128 compute values after each submission and that the three results are identical. Exit 0 OK, 1 wrong or different, 2 timeout, 3 Vulkan error. On the shim: WRONG RESULT (nothing executes). |
| `pan-params` | Every DRM_PANFROST_PARAM the kernel reports (TEXTURE_FEATURES0..3 included) and the driver version. |
| `device/hw-round.sh`, `device/HW-ROUND.md` | The job ordering round for the tablet and how to read it. `install-round.sh <bundle driver folder>` copies them and the programs (stripped) next to a driver made by `../device-driver.sh`. |
