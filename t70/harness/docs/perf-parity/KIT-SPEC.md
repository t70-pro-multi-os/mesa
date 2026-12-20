# GPU bench kit, phase 1: specification

This file is NOT in the repository. It may name the plan (`../PLAN.md`), the study (`../bench.md`, `../kernel.md`) and the reviews (`../REVIEWS.json`, `../review-measurement.md`). Nothing written into the tree may do so.

Three owners implement disjoint files from this text without talking: **runner**, **conditions**, **steps**. Where this text says "MUST", a test of another owner depends on it.

Tree: builder `~/src/wt/port-gpu-bench` (branch `gpu-bench`), on the Mac `~/OrbStack/builder/home/builder/src/wt/port-gpu-bench`. Paths below are relative to it.

Facts used here that were read in source for this spec (kernel formats in section 5) come from the builder's `~/ubuntu-touch-t70pro/kleaf/...` (read only; never write there) and from the upstream copies of glmark2 2023.01 and vkmark 2025.01 in `…/scratchpad/review-measure-dl/` and `…/scratchpad/perf-parity/kit/upstream/` (read only: output formats, options, default lists, flush behaviour). Neither program is installed on the builder, so their output formats come from those sources; `T/vm-check.sh` is where the parsers first meet the real programs. Nothing was run on the tablet. Every interface below that only the tablet can confirm is marked **[device]**; the kit must record what it finds there rather than assume it.

Kernel sources behind section 5 (all under `~/ubuntu-touch-t70pro/kleaf/`):
- gpufreq: the image's kernel is configured with `CONFIG_MTK_GPU_LEGACY=y` (`out/.../mgk_64_k612.user/.config:8915`), so `kernel_device_modules-6.12/drivers/gpu/mediatek/gpufreq/Makefile` builds **`v2_legacy/`**, not `v2/`. Formats: `v2_legacy/gpufreq_debug_legacy.c:60-460`, fix path `v2_legacy/gpufreq_mt6789.c:914-945`, commit gate `:752-780`, debug info `:415-447`, limiter names `v2_legacy/gpuppm_legacy.c:50-83`. The plan and the study cite `v2/`; where the two differ this spec follows `v2_legacy`.
- GED: `kernel_device_modules-6.12/drivers/gpu/mediatek/ged/src/ged_hal.c:80-364`, `ged_dvfs.c:906-931,1000,4283-4313,4895`.
- fmeter: `kernel_device_modules-6.12/drivers/clk/mediatek/clk-fmeter-mt6789.c:266-357` (`CONFIG_COMMON_CLK_MT6789=m`).
- kbase job trace: `vendor/mediatek/kernel_modules/gpu/gpu_mali/mali_avalon/a16w_jm/drivers/gpu/arm/midgard/mali_linux_trace.h:22-49`, `tl/mali_kbase_tracepoints.h:4325-4343`, `mali_kbase_core_linux.c:7483-7488`, `backend/gpu/mali_kbase_jm_hw.c:208`; the built module `out/.../mali_kbase_mt6789_a16w_jm.ko` carries the event (`strings` shows `mali_job_slots_event` and its format line).
- panfrost fdinfo `kernel-6.12/drivers/gpu/drm/panfrost/panfrost_drv.c:527-563`; devfreq `kernel-6.12/drivers/devfreq/devfreq.c:1710-1767`; kbase `core_mask` `…/midgard/mali_kbase_core_linux.c:3297-3315`.

## Changes against the first issue of this text (for owners resuming from partial files)

Files already in the tree from the first attempt follow the first issue. Keep them and change only what this list names:

1. **H procfs formats (conditions, `gpuclock.py`, `modes.py`, `T/fakeroot.py`)**: section 5.2 now gives the formats of the built `v2_legacy` driver: tags `[GPU-OPP]`, `[GPU-REALOPP]` (`FmeterFreq`, `Con1Freq`), `[GPU-Segment]`, `[GPU-LimitC]` (`CeilingIndex`), `[GPU-LimitF]` (`FloorIndex`), `[Common-Status]` (`DVFSState`); fix read-back `fix OPP index: N` / `fixed OPP index is disabled`. Parsers accept both spellings (5.2 says how). The fake root writes the `v2_legacy` spelling by default and the `v2` spelling with `--gpufreq v2`.
2. **H measured clock (conditions)**: `FmeterFreq` 0 means "not measured" (flag), `Con1Freq` is recorded as the programmed clock, and a `fix` pin is also checked through `DVFSState` bit `0x4` (5.4, 5.10).
3. **H shell reading (conditions, runner plan, steps compare)**: a private tracefs instance records kbase job starts of every process except the workload; new condition setting `h_job_trace`, state entry kind `rmdir`, evidence `shell.jobs_per_s` and `gpu_others`, void rule `gpu_background`, preflight warning `no_job_trace`, condition `BN` also in H1 (5.5, 5.6, 5.9, 5.10, 7.1).
4. **vkmark probe (steps, `vkmark.py`)**: the inventory probe names the counted runs' `--pixel-format` and `-p`; compare reads its `Selected swapchain format` (6.2, 6.5).
5. **Display hold before preflight (runner)** and a 5 s wait for the panel (4.4, 7.2).
6. **Unit restarts (conditions)**: snapshots at the gate, at `begin()`, every `sampler.units_every_s` and at `end()`; the kit's own CPU time and its children's are not "other" load (5.6, 5.10).
7. **Second H boot (runner `D/plan.json`, steps compare)**: more repetitions, the bracket names one condition for both H boots (7.1).
8. `ConditionError` is defined in `state.py` and re-exported by `conditions.py` (4.2).
9. **Runner, `paths.py`**: add `rmtree_instance()` (2.2) and `rmtree_instance` to the functions 4.1 lists.
10. **Steps, `stats.py`/`compare.py`/`report.py`**: `bracket` is `{"first": [boot, cond], "second": [boot, cond]}`; fewer than `min_valid` values on a bracket side leave the line provisional; `stats.indirect_shell_ok`; the probe-format check; rule names `gpu_background` and `shell_unverified` (6.4, 6.5). Fake `vkmark -d` prints the format lines (11.3).
11. **Conditions, `T/fakeroot.py`**: `--gpufreq`, `--no-tracefs`, the tracefs emulation and the scenario keys `others_draw`, `trace_lost`, `dvfs_drop_at_s`, `fmeter_zero` (11.1, 11.2). New file `G/jobtrace.py` (section 1).
12. **Runner, `D/plan.json`**: the plan of 7.1 as revised (thresholds, `h_job_trace`, `units_every_s`, `indirect_shell_ok`, BN in H1, H2 blocks, comparisons); `plan.py` validation of 7.1; `host/build-rootfs.sh` comment text (section 1).

---

## 0. Rules for all three owners

1. Touch only your own files (section 1). Do not commit, push, stash or change branches. No sudo, no package installation, no image or package builds. Light commands only.
2. Python 3 standard library only (image: 3.14). No third-party import, not even ones that happen to be in the image. Shebang `#!/usr/bin/python3` on the entry point and on fake programs written in Python; POSIX `sh` for shell files (`#!/bin/sh`, must pass `sh -n` and run under dash). Second line of every program and module: `# SPDX-License-Identifier: GPL-3.0-or-later`. English identifiers and messages.
3. Text rule for everything in the tree (comments, docstrings, help, README, test names, sample files): say what the code does and why it must be so, present tense. No dates, no "found on", no test results, no "not tested on the device", no "phase 1" / "phase 2" or other history of the work, no names of sessions, reviews or scratch files (the record field `phase` with values `warmup` and `measure` is a name of the data, not history). Limits are stated as properties ("vkmark prints whole frames per second; a value n stands for the interval [n, n+1)").
4. Every system path goes through `paths.root()` (section 2.2). No module may contain a literal open of `/sys`, `/proc`, `/etc`, `/run`, `/dev`, `/var` without it.
5. External programs go through `tools.run()` or the launcher. Allowed programs, complete list: `systemd-run`, `systemctl` (`show`, `show-environment`, `is-active`, `reset-failed`; `stop`/`kill` only on units named `t70pro-gpu-bench*`), `uclampset`, `repowerd-cli display on`, `dpkg-query`, `eglinfo`, `vulkaninfo`, `wayland-info`, `waydroid status`, `getprop`, `/usr/libexec/t70pro/gpu-floor` (no argument), `/usr/libexec/t70pro/kms-vulkan env`, and the workload programs of the plan. Never: anything that restarts or powers off, `lxc-*`, `t70pro-gpu-mode` with an argument, anything of the modem, SIM or USB configuration, `/dev/uinput` or any other input injection, `waydroid` with another verb, `systemctl start|stop|restart` of units that are not the kit's own.
6. The kit changes only run-time state, and every change is entered in the state file before it is made (section 5.9). It writes nothing under `/etc`, nothing in a home directory, nothing that a later boot reads except its own records under the log directory. Its only writes outside its own directories are the files section 5 names (clock, floor, profiling files) and its own tracefs instance.
7. Do not write `__pycache__` into the tree: run Python with `-B` (the test script exports `PYTHONDONTWRITEBYTECODE=1`).
8. Scratch files of tests go to a `tempfile` directory and are removed.

---

## 1. Files and owners

Module directory: `overlay/system/usr/lib/t70pro/gpu-bench/gpubench/` (a package; the entry point puts its parent on `sys.path`). Abbreviated `G/` below. Data: `overlay/system/usr/share/t70pro/gpu-bench/` = `D/`. Tests: `tests/gpu-bench/` = `T/`.

| File | Owner | Purpose |
|---|---|---|
| `overlay/system/usr/bin/t70pro-gpu-bench` (mode 0755) | runner | Entry point: `run`, `resume`, `status`, `plan`, `inventory`, `trend`, `compare`, `restore`. Its docstring is the operator's manual (what a round is, the command for each of the three boots, where the records are, how to stop and how to put settings back) and `--help` prints it. It only parses arguments and calls `runner.py` / `compare.py`: no logic of its own. |
| `G/__init__.py` | runner | `SCHEMA = 1`; nothing else. |
| `G/paths.py` | runner | Root-relative paths, data and log directories (2.2). |
| `G/tools.py` | runner | `run()` and `have()` for external programs (4.1). |
| `G/records.py` | runner | Durable writes, JSON lines, kernel-log marks (4.1, 3). |
| `G/plan.py` | runner | Load, validate, filter and expand the plan; time estimate (7). |
| `G/runner.py` | runner | Rounds, boots, step sequencing, retries, resume, restore-on-start, signals, the transient unit (3, 4.4). |
| `G/launcher.py` | runner | Starts a workload in the session user's manager (or as root with an explicit environment), start gate, uclamp, time limit, output with arrival times, display-on hold (4.4). |
| `G/inventory.py` | runner | The inventory step (7.5). |
| `G/trend.py` | runner | Mode K trend workloads `kmscube` and `vkcube` (registered with the workload registry) and the KMS card lookup (7.6). |
| `D/plan.json` | runner | The default run plan, exactly as in 7.1. |
| `host/build-rootfs.sh` (edit) | runner | Add `strace wayland-utils` to `extra_packages` (the line `    libdrm-tests drm-info` becomes `    libdrm-tests drm-info strace wayland-utils`) and to the package comment block, after the `glmark2-es2-wayland` entry: `#   strace, wayland-utils (wayland-info)` / `#                                    system-call counts and the Wayland globals a` / `#                                    session offers, for the GPU benchmark kit` / `#                                    (t70pro-gpu-bench) and the checks beside it`. File edit only; first check with `ps` that no process runs a script from this worktree. |
| `README.md` (edit) | runner | One row in "Contents" for `tests/gpu-bench/`, one paragraph in "Testing" (what the kit measures, the three commands of a round). |
| `T/run-tests.sh` | runner | Runs every `test_*.py`, syntax checks, the allow-list and text-rule greps (11.5). |
| `T/test_runner.py` | runner | Records, plan, launcher on fakes, end-to-end round on a fake root with kill-and-resume (11.4). |
| `T/plan-test.json` | runner | A plan with tiny windows and two short workloads for the tests. |
| `T/plan-vm.json`, `T/vm-check.sh` | runner | Check of the real programs in the Lomiri VM (11.6). |
| `T/fakebin/systemd-run`, `systemctl`, `uclampset`, `repowerd-cli`, `dpkg-query`, `eglinfo`, `vulkaninfo`, `wayland-info`, `waydroid`, `getprop`, `kmscube`, `vkcube` | runner | Fake programs (11.3). |
| `G/modes.py` | conditions | `Mode`, `detect()`, shell processes (5.1). |
| `G/gpuclock.py` | conditions | GPU clock of each stack: table, read, pin, release, time at each frequency, measured clock (5.2-5.4). |
| `G/floors.py` | conditions | CPU and DRAM floors, thermal guard, panfrost profiling switch (5.5). |
| `G/jobtrace.py` | conditions | Stack H: the private tracefs instance with kbase's job-start event, its filter per step, the count per process (5.5, 5.6). |
| `G/state.py` | conditions | The applied-state file, `ConditionError` and `restore_all()` (5.9). |
| `G/sampler.py` | conditions | The 1 Hz sampler (5.6). |
| `G/kmsg.py` | conditions | Kernel log follower (5.8). |
| `G/gates.py` | conditions | Preflight, gates before a step, `judge()` and `kernel_findings()` (5.7, 5.10). |
| `G/conditions.py` | conditions | The facade the runner calls: `Conditions`, `Probe` (4.2). |
| `T/fakeroot.py` | conditions | Builds a fake root for either stack and both chip grades, and emulates the kernel's reaction to writes (11.1, 11.2). |
| `T/test_conditions.py` | conditions | Read, pin, release, restore after every way of ending, sampler, gates, every void rule. |
| `G/workloads/__init__.py` | steps | Registry `get()`, `register()`, `inventory_commands()` (4.3). |
| `G/workloads/base.py` | steps | `Command`, `Parsed`, scene-list reader, renderer check shared by both programs. |
| `G/workloads/glmark2.py` | steps | glmark2 command line and parser (6.1). |
| `G/workloads/vkmark.py` | steps | vkmark command line and parser, WSI variants (6.2). |
| `G/stats.py` | steps | Interval statistics on log ratios, Student t table, verdict rule (6.4). |
| `G/compare.py` | steps | Load a round, pair, check comparability, verdicts, re-judge (6.5). |
| `G/report.py` | steps | `REPORT.txt` and `report.json` (6.6). |
| `D/scenes/glmark2-default.txt`, `glmark2-subset.txt`, `glmark2-sweep.txt`, `vkmark-default.txt`, `vkmark-sweep.txt` | steps | Scene lists (6.3). |
| `T/fakebin/glmark2-es2-wayland`, `glmark2-es2-drm`, `vkmark` | steps | Fake programs printing the real output format (11.3). |
| `T/samples/*.txt` | steps | Outputs in the real format for parser tests: both stacks, a software renderer, a cut-off run, a failed scene. |
| `T/test_workloads.py`, `T/test_stats.py`, `T/test_compare.py` | steps | Parsers, hand-checked statistics, verdicts on made-up rounds (level, K 3 % behind, K 5 % ahead, noisy, void, missing scene, size mismatch, WSI variants, no bracket). |

Not modified: `overlay/system/usr/libexec/t70pro/gpu-panfrost-test` and every other existing file. No unit file is added: the run is a transient unit.

---

## 2. Run-time environment

### 2.1 Commands (runner)

```
t70pro-gpu-bench run [--new-round] [--plan FILE] [--skip W1,W2] [--boot NAME] [--foreground] [--force]
t70pro-gpu-bench resume            the same as run, but an error when there is no current round
t70pro-gpu-bench status            round, boots done, running or not, last records, applied settings, next step, time left
t70pro-gpu-bench plan [--plan FILE] [--boot NAME]   the expanded step list with the time estimate; changes nothing
t70pro-gpu-bench inventory [DIR]   the inventory step alone
t70pro-gpu-bench trend             the mode K trend boot of the plan (boot "KT"), in its own round "trend"
t70pro-gpu-bench compare [ROUND_DIR] [--rejudge] [--plan FILE] [--out DIR] [--exit-verdict]
t70pro-gpu-bench restore           put back everything the state file names; stop leftover kit units
```

- `run` without `--foreground`, as root on the tablet, starts itself as a transient unit and returns:
  `systemd-run --collect --unit=t70pro-gpu-bench -p KillMode=mixed -p TimeoutStopSec=30 -p ExecStopPost="/usr/bin/t70pro-gpu-bench restore" /usr/bin/t70pro-gpu-bench run --foreground …`. A failed unit of that name is cleared with `systemctl reset-failed` first; an active one is exit 4. With `T70_BENCH_ROOT` set it always runs in the foreground.
- A round is created only by `--new-round` or when there is no current round. Later boots load the round's own `plan.json`, never the system's: the plan cannot differ between the boots of a round. `--plan` and `--skip` are accepted only with a new round. `--skip` removes those workloads from every block; the filtered plan is the round's plan.
- Which plan boot runs: the first name in `order` that is not complete. Its `mode` must be this boot's stack, otherwise exit 3 with a sentence that names the expected stack. `--boot NAME` runs that plan boot instead (its mode must still match).
- `compare` reads files only: it runs on any machine on a copied round directory.

### 2.2 Environment variables and paths

| Variable | Meaning | Default |
|---|---|---|
| `T70_BENCH_ROOT` | Prefix for every system path. Empty on the tablet. | `""` |
| `T70_BENCH_LIB` | Directory that holds the `gpubench` package. | `/usr/lib/t70pro/gpu-bench` |
| `T70_BENCH_SHARE` | Data directory. | `root("/usr/share/t70pro/gpu-bench")` |
| `T70_BENCH_LOG` | Records base. | `root("/var/log/t70pro-gpu/bench")` |
| `T70_BENCH_STACK` | Forces the stack: `H`, `K` or `X`. `X` is a machine without GPU clock control (the VM): no pin, no clock rules, the software-renderer rule off. | unset |

`PATH` is never changed by the kit; tests prepend `T/fakebin`.

Fixed paths (all through `paths.root()`): run directory `/run/t70pro/gpu-bench/` (lock file `lock`, state file `applied.json`, start gates `gate.<seq>`), kernel log `/dev/kmsg`, stack files `/run/t70pro/gfx-mode`, `/run/t70pro/gpu-session`, tracefs `/sys/kernel/tracing` (else `/sys/kernel/debug/tracing`) with the kit's instance `instances/t70pro-gpu-bench`.

`paths.rmtree_instance(path)` removes a tracefs instance: `os.rmdir()` on the tablet (tracefs removes an instance with its files); on a fake root, where the instance is an ordinary directory with files in it, `shutil.rmtree()`. It is the only place where the fake root changes behaviour.

### 2.3 Exit codes

| Code | Meaning |
|---|---|
| 0 | Done: the boot's part of the plan is complete; report written; status printed |
| 1 | Internal error (traceback in the journal; settings restored) |
| 2 | Usage |
| 3 | Not runnable here: wrong stack for the next plan boot, stack files inconsistent, no round for `resume`, unknown workload or condition in the plan |
| 4 | Preflight failed, or a run is active already. The failures are printed, one per line |
| 5 | The boot cannot be used further (the GPU clock is at its safe point, a unit keeps restarting). Resumable in a later boot or once the cause is gone |
| 6 | Interrupted by a signal; settings restored |
| 7 | A setting could not be put back; each is named |
| 10, 11 | `compare --exit-verdict` only: 10 a FAIL exists; 11 no FAIL, but an UNDECIDED or VOID exists |

---

## 3. Records

### 3.1 Layout

```
<LOG>/current                                  one line: the current round's name (replaced atomically)
<LOG>/<round>/plan.json  plan.sha256           the round's plan, written once
<LOG>/<round>/ROUND                            JSON lines: round and boot events
<LOG>/<round>/<boot>/PROGRESS                  JSON lines: one before and one after every step
<LOG>/<round>/<boot>/kernel.log                the whole kernel log of the boot (stack H only; K has its own service) 
<LOG>/<round>/<boot>/pstore-of-previous/       copied first thing when the previous boot of this round did not end cleanly
<LOG>/<round>/<boot>/000-inventory/…
<LOG>/<round>/<boot>/<NNN>-<cond>-<workload>-<w|rN>-a<k>/
    cmd  env  [benchmarks.txt]  stdout.txt  stdout.times  sampler.csv  kernel.txt
    gpu-before.txt  gpu-after.txt  [jobs.txt]  result.json  rc
<LOG>/<round>/REPORT.txt  report.json          written by compare (replaced atomically)
```

- `<round>` = `r<NNN>-<yyyymmdd>` (next free number). `<boot>` = `h-`, `k-` or `x-` plus the first 8 characters of the kernel's boot id. `<NNN>` = running number of the step within the boot directory, retries included. `w` = warm-up, `rN` = repetition N, `a<k>` = attempt k.
- Directories 0755, files 0644 (the session user reads `benchmarks.txt`).

### 3.2 Durability (runner; `records.py`)

- `write_once`: write to `<name>.tmp`, `fsync`, rename, `fsync` the directory. Refuses an existing target. Records are never rewritten.
- `append_line`: `O_APPEND`, one `write`, `fsync`; `fsync` the directory when the file is created.
- Order for a step, each followed by its sync before the next begins: step directory, `cmd`, `env` → PROGRESS `start` → kernel-log mark `t70pro-gpu-bench: start <dir>` → workload → `stdout.txt`, `stdout.times`, `rc` → `sampler.csv`, `kernel.txt`, `gpu-after.txt`, `jobs.txt` → `result.json` → PROGRESS `end`.
- The sampler appends and syncs its file every `sampler.sync_s` seconds; `stdout.txt` is synced every 5 s while the program runs.

### 3.3 PROGRESS and ROUND lines

Every line: `{"t_wall": "<UTC ISO 8601>", "t_mono": <s>, "event": …}` plus:

| File | event | Further keys |
|---|---|---|
| ROUND | `round-start` | `round`, `plan_sha256` |
| ROUND | `boot-start` | `boot` (plan name), `dir`, `boot_id`, `mode`, `resumed` (bool) |
| ROUND | `start-temps` | `boot`, `temps` {zone: °C}, `battery` {…}, `brightness` |
| ROUND | `boot-done` / `boot-unusable` / `boot-interrupted` | `boot`, `dir`, `detail` |
| PROGRESS | `condition` | `condition`, `applied` (4.2) or `skipped` with `code`, `detail` |
| PROGRESS | `start` | `seq`, `dir`, `key`, `attempt` |
| PROGRESS | `end` | `seq`, `dir`, `key`, `attempt`, `status`, `voids` [rule names] |
| PROGRESS | `skip` | `key`, `attempt`, `code`, `detail` (a gate that did not open) |
| PROGRESS | `interrupted` | `seq`, `dir`, `key`, `attempt` (written at resume for a `start` without `end`) |
| PROGRESS | `released` | `not_restored` [..] |

`key` = `<plan boot>/<condition>/<warmup|measure>/<workload>/r<N>` (`r0` for a warm-up).

### 3.4 `result.json` (written by the runner; read by compare)

```json
{
 "schema": 1,
 "key": "H1/A/measure/gl-2240/r3", "attempt": 1, "seq": 17, "dir": "017-A-gl-2240-r3-a1",
 "round": "r001-20261203", "boot": "H1", "boot_id": "…", "mode": "H", "chip": "MT6789",
 "condition": "A", "phase": "measure", "workload": "gl-2240", "kind": "glmark2", "rep": 3,
 "spec": { …the workload's plan entry… },
 "cmd": {"argv": ["…"], "env": {"…": "…"}, "variant": "", "offscreen": true, "context": "session", "timeout_s": 300},
 "t": {"start_wall": "…Z", "go_mono": 0.0, "timed_start_mono": 0.0, "end_mono": 0.0, "wall_s": 0.0},
 "exit": {"rc": 0, "timed_out": false, "signal": null},
 "launcher": {"unit": "t70pro-gpu-bench-17-a1.service", "pid": 1234, "user": "phablet", "uclamp_min": 410, "uclamp_readback": 410},
 "applied": { …4.2 prepare()… },
 "gate": { …5.7… },
 "evidence": { …5.10… },
 "parsed": { …4.3 Parsed as a dict… },
 "voids": [{"rule": "shell_drawing", "detail": "…", "source": "conditions"}],
 "flags": ["warm_start"],
 "status": "valid"
}
```

`status`: `valid` (ran to its end, parsed, no void) · `void` (ran, a condition was not met: kept, never in a verdict) · `failed` (did not run to its end or could not be parsed) · `skipped` (not started).

### 3.5 Resume (runner)

- A step is done when a `result.json` that parses exists for its key with status `valid`, or when `attempts_max` attempts of it exist (any status, `interrupted` and `skip` included). After a void, failed, skipped or interrupted attempt the same repetition is tried again at once, behind a new gate, up to `attempts_max` (3). A workload that stops the tablet three times is given up, not looped.
- A `start` without `end` in an earlier process or boot gets an `interrupted` line; a `result.json` that does not parse counts as interrupted.
- A block that is resumed applies its condition again and runs its warm-ups again (they are per boot and per process).
- A new boot of the same stack continues the unfinished plan boot in a new boot directory; the records then show two boot ids for it.

---

## 4. Interfaces

Plain dicts cross owner boundaries, except three dataclasses: `modes.Mode`, `workloads.base.Command`, `workloads.base.Parsed`.

### 4.1 runner → everyone

```python
# paths.py
def root(path: str) -> str                 # T70_BENCH_ROOT + absolute path
def fake() -> bool                         # T70_BENCH_ROOT is set
def share(*parts: str) -> str
def log_base() -> str
def run_dir() -> str                       # root("/run/t70pro/gpu-bench"), created 0755
def read(path: str, default=None)          # stripped text of root(path); default when missing or unreadable
def read_raw(path: str)                    # unstripped text or None
def write(path: str, text: str) -> None    # text + "\n" to root(path); OSError passes through
def exists(path: str) -> bool
def glob(pattern: str) -> list             # matches under the root, returned WITHOUT the root prefix, sorted
def rmtree_instance(path: str) -> None     # removes a tracefs instance (2.2); OSError passes through

# tools.py
def run(argv: list, timeout: float = 20, env: dict | None = None) -> tuple   # (rc, merged output); rc 127 program missing, 124 time limit
def run_user(mode, argv: list, timeout: float = 20) -> tuple   # the same as the session user, with XDG_RUNTIME_DIR and the session bus address; no user switch when not root
def have(name: str) -> bool

# records.py
def write_once(path: str, data) -> None
def write_json(path: str, obj) -> None           # sorted keys, indent 1, through write_once
def replace_json(path: str, obj) -> None         # atomic replace; for state files and reports only
def replace_text(path: str, text: str) -> None
def append_line(path: str, text: str) -> None
def append_json(path: str, obj) -> None
def read_json(path: str)                         # None when missing or not valid JSON
def read_jsonl(path: str) -> list                # a torn last line is dropped
def kmsg(text: str) -> None                      # "t70pro-gpu-bench: <text>" to root("/dev/kmsg"); never raises
def redact_env(env: dict) -> dict                # value "(redacted)" for names matching (?i)token|secret|passw|api_?key|cookie|auth
```

### 4.2 conditions → runner

```python
# modes.py
@dataclass(frozen=True)
class Mode:
    stack: str        # "H", "K" or "X"
    session: str      # "lomiri" or "headless"
    boot_id: str
    chip: str         # "MT6789", "MT6789T" or "unknown"
    user: str | None  # the session user: owner of the lomiri process; None when headless
    uid: int | None
    gid: int | None
def detect(plan: dict) -> Mode                     # raises ModeError(detail) when the stack files and the drivers disagree
def shell_pids(mode: Mode) -> dict                 # {"lomiri": [pid…], "lomiri-system-compositor": [pid…]} (the second only on H)

# conditions.py
ConditionError                                     # = state.ConditionError (defined there: code: str; detail: str)
class Conditions:
    def __init__(self, plan: dict, mode: Mode, boot_dir: str)   # starts the kernel log follower
    def preflight(self) -> list                    # [{"level": "fail"|"warn", "code": str, "detail": str}]
    def describe(self, out_dir: str) -> dict       # inventory of clocks, limits, thermal state; raw copies into out_dir
    def start_temps(self) -> dict                  # {"temps": {zone: °C}, "battery": {...}, "brightness": int|None}
    def wait_for_start_temps(self, ref: dict) -> dict   # {"ok": bool, "waited_s": float, "now": {...}}
    def prepare(self, name: str) -> dict           # applies condition `name`; returns the applied descriptor
    def next_method(self) -> dict | None           # the next GPU pin method of this condition, applied; None when there is none
    def gate(self, offscreen: bool) -> dict        # waits; returns the gate result (5.7)
    def begin(self, step_dir: str, pid: int | None, offscreen: bool, panel_probe: bool = True) -> "Probe"
    def release(self) -> list                      # undoes the current condition; returns what could not be put back
    def close(self) -> list                        # release() and stop the follower
class Probe:
    def mark(self, name: str) -> None              # "go", "preroll_start", "timed_start"; later calls of a name are ignored
    def end(self) -> dict                          # stops the sampler, writes sampler.csv, kernel.txt, gpu-after.txt, jobs.txt (H with the job trace); returns the evidence

# gates.py  (pure functions: no file access, usable by compare on any machine)
def judge(evidence: dict, rules: dict, ctx: dict) -> list      # [{"rule": str, "detail": str, "stop_boot": bool}]
def kernel_findings(lines: list, patterns: dict) -> dict       # {"gpu_errors": [..], "safe_point": bool}

# state.py
def add(entry: dict) -> None ; def remove(entry_id: str) -> None ; def entries() -> list
def restore_all() -> list                          # puts back every entry, newest first; returns the failures
```

Applied descriptor (returned by `prepare`, stored in every result of the block):

```json
{"condition": "B", "title": "equal clock 921 MHz",
 "gpu": {"mode": "pin", "method": "fix", "pinned_hz": 921000000, "index": 6,
         "top_hz": 1003000000, "limit_hz": 1003000000, "table_hz": [1003000000, …]},
 "cpu_floor": {"policy0": 2000000, "policy6": 2200000},
 "dram_floor_hz": 3718000000,
 "k_profiling": null,
 "h_job_trace": {"wanted": 1, "active": true, "event": "mali/mali_job_slots_event", "tracefs": "/sys/kernel/tracing"},
 "thermal_guard": {"ok": true, "ttj": 95000}}
```

`gpu.mode` `as_is`: `method` is `as_is`; `pinned_hz` is null on H and, on K, the effective highest frequency when the lowest equals it at that moment (the shipped floor), else null. `limit_hz` is the highest frequency the stack allows now (H: table top; K: `max_freq`). `cpu_floor` and `dram_floor_hz` are null when not applied. `k_profiling` is 0 or 1 on K, null elsewhere. `h_job_trace` is null on K and X; on H `active` is false when the condition wants it and tracefs or the event is missing (the preflight warned; the step falls back to the indirect shell readings, 5.10).

`ctx` for `judge`: `{"stack": "H", "condition": "B", "offscreen": true, "pinned_hz": 921000000 | null, "limit_hz": 1003000000}` (the last two from the applied descriptor).

`release()` reads every file it touched again and compares it with what it read before `prepare()` (for the devfreq range: the effective values); each difference is returned as not restored. The runner prints them and ends with exit 7 after finishing its records.

A void from `judge()` may carry `stop_boot` (the boot cannot give further results) or `stop_block` (the current condition was given up: the runner calls `release()` and skips the rest of the block with PROGRESS `condition` … `skipped`).

### 4.3 steps → runner

```python
# workloads/base.py
@dataclass
class Command:
    argv: list            # the same in both stacks
    env: dict             # variables added to the session's environment; {} for most
    timeout_s: int
    offscreen: bool       # the shell must not draw while this runs
    context: str          # "session": in the session user's manager; "system": as root with env as the whole environment
    variant: str          # printed on every report line: "", "wsi=shipped", "wsi=sw,linear"
    files: dict           # name -> text, written into the step directory before the start
    preroll_start: str    # regex searched in the output as it arrives, also in an unfinished line: the untimed scene has begun
    timed_start: str      # regex matched against complete lines: from this line on the scenes count
@dataclass
class Parsed:
    ok: bool              # ran to its end and every scene of the list reported
    detail: str           # why not, when ok is false
    renderer: dict        # {"api": "gles", "vendor": …, "renderer": …, "version": …} | {"api": "vulkan", "device": …, "vendor_id": …, "driver_version": …}
    surface: dict         # what was drawn into: {"size": "2240x1400", "config": "buf=32 r=8 …", "frame_end": "finish"} | {"size": …, "format": "B8G8R8A8_SRGB", "present": "mailbox"}
    scenes: list          # [{"key": "<line of the scene list>", "name": "<as printed>", "status": "ok"|"unsupported"|"failed", "fps_lo": f, "fps_hi": f, "frame_ms": f|None, "cpu_busy": int|None, "shader_ms": f|None}]; the untimed scene is not in it
    voids: list           # [{"rule": "software_renderer"|"unexpected_renderer", "detail": …}]
    flags: list           # e.g. "swap_interval_not_set"

# workloads/__init__.py
def get(kind: str)                         # object with command() and parse(); KeyError for an unknown kind
def register(kind: str, workload) -> None
def inventory_commands(mode, plan: dict) -> list   # [{"name": str, "argv": [...], "env": {...}, "context": "session", "timeout_s": int}], untimed probes (6.2)
# a workload object:
#   command(spec: dict, step_dir: str, mode, plan: dict) -> Command
#   parse(spec: dict, step_dir: str, mode, plan: dict) -> Parsed        # reads stdout.txt; tolerates a missing or cut-off file

# compare.py
def main(round_dir: str, plan_path: str | None = None, rejudge: bool = False, out_dir: str | None = None) -> int   # 0, 10 or 11
```

Kinds in this kit: `glmark2`, `vkmark` (steps), `kmscube`, `vkcube` (runner, `trend.py`).

### 4.4 The step sequence (runner)

For every step, in this order:

1. `gate = conditions.gate(cmd.offscreen)`. Not `ok`: PROGRESS `skip`, the attempt counts; with `stop_boot` the run ends with exit 5.
2. Step directory; `cmd` (one argument per line), files of `cmd.files`; PROGRESS `start`; `records.kmsg("start <dir>")`.
3. `launched = launcher.start(cmd, step_dir, seq, attempt)`: the program is created but waits at its start gate; uclamp is on its only thread; `env` is written: the waiting process's own environment (`/proc/<pid>/environ`, redacted); when that cannot be read, the session manager's environment plus `cmd.env`, and the first line says so.
4. `probe = conditions.begin(step_dir, launched.pid, cmd.offscreen)`; `probe.mark("go")`; `launched.go()`.
5. `launched.wait(on_event)`: the launcher writes `stdout.txt` and `stdout.times` and calls `on_event("preroll_start")`, `on_event("timed_start")` when the two patterns first match; the runner passes them to `probe.mark()`.
6. `evidence = probe.end()`.
7. `parsed = workload.parse(...)`.
8. `voids` = `judge(evidence, plan["void_rules"], ctx)` + `parsed.voids` + the launcher's own (`uclamp_not_applied`). `status` by 3.4. `result.json`; PROGRESS `end`.
9. A void with `stop_boot`: ROUND `boot-unusable`, `conditions.close()`, exit 5.
10. A warm-up that is void for `clock_not_held` or `clock_unverified`: `conditions.next_method()`; when it returns a method the warm-up is repeated with it (recorded in PROGRESS `condition`), else the block goes on as it is and its steps stay void.

Block order (7.2): `prepare` → warm-ups → passes round-robin → `release`. A `ConditionError` in `prepare` skips the block (PROGRESS `condition` with `skipped`).

Launcher details (MUST, the fakes depend on them):

- Session context, as the session user (`subprocess.Popen(user=, group=, extra_groups=)`; no user switch when not root), with `XDG_RUNTIME_DIR=/run/user/<uid>` and `DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/<uid>/bus`:
  `systemd-run --user --collect --wait --pipe --quiet --unit=t70pro-gpu-bench-<seq>-a<k> -p RuntimeMaxSec=<timeout_s> -p TimeoutStopSec=5 [--setenv=K=V …] /bin/sh -c 'read -r _ < "$0" && exec "$@"' <gate fifo> <argv…>`
  The program thus gets the whole environment of the session's manager; nothing is copied by name.
- The gate FIFO is `run_dir()/gate.<seq>` (0644). The unit's main pid (`systemctl --user show -p MainPID --value <unit>`, polled up to 5 s) is the shell waiting on the FIFO; `uclampset -m <uclamp_min> -p <pid>` is applied to it and read back (`uclampset -p <pid>`), so every thread the program creates inherits it. `go()` writes one line into the FIFO. The pid stays the program's pid.
- System context: the same shell line started directly as root with `cmd.env` as the complete environment.
- Output: one stream (stderr into stdout), read as it arrives. `stdout.times` has one line per output line: seconds since `go`, three decimals.
- Time limit: the unit's own, and the runner's at `timeout_s + 20` s (`systemctl --user stop <unit>`); then `rc` 124, `timed_out` true.
- Display: before the preflight the launcher starts `repowerd-cli display on` (`/usr/sbin`, found through `PATH`) and keeps it until the run ends: it holds the screen on for as long as it lives, and Ubuntu Touch suspends the tablet when the screen goes off. Its pid is a state entry. Then up to 5 s for the backlight to read above 0, so that the preflight's `display_off` sees the held state. A missing program is a flag, not an error.
- The runner pins itself to the CPUs of the cpufreq policy with the lowest `cpuinfo_max_freq`, so the sampler never takes time on a big core.
- At every start: `state.restore_all()`, then `systemctl --user stop 't70pro-gpu-bench-*.service'` for leftovers.
- `SIGTERM`, `SIGINT`, `SIGHUP`: stop the running unit, PROGRESS `interrupted`, `conditions.close()`, exit 6.

---

## 5. Conditions (owner: conditions)

### 5.1 Stack detection

- `K` when `/run/t70pro/gfx-mode` reads `kms`, else `H`. Cross-check: K needs `/sys/module/panfrost` and a devfreq device whose `device/driver` link ends in `panfrost` (default `/sys/class/devfreq/13000000.gpu`); H needs `/proc/gpufreqv2/gpu_working_opp_table` and `/sys/kernel/ged/hal`. Disagreement: `ModeError`.
- Session: `/run/t70pro/gpu-session` (`headless`), default `lomiri`.
- Shell processes: scan `/proc/[0-9]*/comm` for `lomiri` and (H) `lomiri-system-c` (the kernel cuts the name at 15 characters). Session user = `Uid` of the `lomiri` process.
- Chip: H: `WorkingOPPNum` of the `[GPU-Segment]` line of `/proc/gpufreqv2/gpufreq_status` (38 → `MT6789`, 45 → `MT6789T`); K: number of `available_frequencies` (12 → `MT6789`, 14 → `MT6789T`). Tables (read in source): H signed table 1100…390 MHz in 45 points, the MT6789 working table starts at 1003 MHz, so 921, 700 and 390 MHz are working indexes 6, 25 and 37; K 390, 467, 545, 622, 700, 745, 790, 835, 880, 921, 962, 1003 MHz, plus 1045 and 1100 on an MT6789T. Every frequency of the plan's conditions is in both tables.

### 5.2 Stack H clock (formats read in source, `v2_legacy`)

| What | File | Format |
|---|---|---|
| Table | `/proc/gpufreqv2/gpu_working_opp_table` | one row per point, top first: `[06] freq: 921000, volt: …, vsram: …, posdiv: …, margin: …, power: …` (kHz). Row number = working index. Parse `^\[(\d+)\]\s*freq:\s*(\d+)`. |
| Status | `/proc/gpufreqv2/gpufreq_status` | first line `[GPUFREQ-DEBUG] Current Status of GPUFREQ`, then `<tag> <Key>: <value>, <Key>: <value>…` lines (tag padded to 15 columns): `[GPU-OPP] Index: 6, Freq: 921000, Volt: …, Vsram: …`; `[GPU-REALOPP] FmeterFreq: 921100, Con1Freq: 921000, ReguVolt: …, ReguVsram: …`; `[GPU-Power] PowerCount: …`; `[GPU-Segment] SegmentID: 1, WorkingOPPNum: 38, SignedOPPNum: 45`; `[GPU-LimitC] CeilingIndex: 0, Limiter: 0, Priority: …`; `[GPU-LimitF] FloorIndex: 37, Limiter: …, Priority: …`; several `[Common-Status]` lines, one of them `DVFSState: 0x0004, ShaderPresent: 0x…`. Frequencies in kHz. Reading the file runs the frequency meter while the GPU is powered (a short busy wait with interrupts off in the clock driver), and reads `FmeterFreq` and `Con1Freq` as 0 while it is not: read it only in `describe`, after a pin, once per step during the untimed scene, and at the end of a step. |
| Limiters | `/proc/gpufreqv2/limit_table` | header `[id] [name] [priority] [ceiling] [floor] [c_enable] [f_enable]`, then one row per limiter, columns separated by spaces; names `SEGMENT`, `DEBUG`, `THERMAL_AP`, `THERMAL_EB`, `SRAMRC`, `BATT_OC`, `BATT_PERCENT`, `LOW_BATT`, `PBM`, `APIBOOST`, `POWERHAL`, `FIXCMD`. Saved as text; parsed by column name. |
| Fixed point | `/proc/gpufreqv2/fix_target_opp_index` | write a working index, `-1` releases (`min` is also accepted; the kit does not use it). Read: `[GPUFREQ-DEBUG] fix OPP index: 6`, `[GPUFREQ-DEBUG] fixed OPP index is disabled`, or `… invalid state of OPP index: n` |
| Now | `/sys/kernel/ged/hal/current_freqency` | `<index> <kHz>` |
| Load | `/sys/kernel/ged/hal/gpu_utilization` | `<loading> <block> <idle>` (percent) |
| Time per point | `/sys/kernel/ged/hal/opp_logs` | `Last TS: n`, `GPU Freq(MHz)  Time(ms)`, then one row per point in working-table order: a `*` (the current point) or a space, MHz (`%4u`), active ms. Map rows to indexes by position, not by the MHz number. GED adds `elapsed ms × load / 100` to the row of the index gpufreq last committed (`gpufreq_get_cur_oppidx`) each time it computes the load, and only while the GPU is powered. `Not Supported.` when GED's KPI is off or the module parameter `gpu_opp_logs_enable` is 0 (default 1). |
| Floor / ceiling | `/sys/kernel/ged/hal/custom_boost_gpu_freq`, `custom_upbound_gpu_freq` | write an index; read: first line the index, then text |
| Cores | `/sys/class/misc/mali0/device/core_mask` (lines `Current debug core mask : 0x…`, `Current desired core mask : 0x…`, `Current in use core mask : 0x5`, …), `/sys/kernel/ged/hal/dcs_mode` | sampled every second |

Parsing `gpufreq_status` (MUST accept both spellings, so a kernel built with the other gpufreq tree still parses): each line `^\[([^\]]+)\]\s+(.*)$`; the tag is normalised by replacing runs of `-` and spaces with one space and upper-casing; the body is split at `, ` into `Key: value` pairs; pairs of lines with the same normalised tag are merged.

| Normalised tag (`v2_legacy` / `v2`) | Keys used |
|---|---|
| `GPU OPP` / `GPU OPP` | `Index`, `Freq` |
| `GPU REALOPP` / `GPU REALOPP` | `FmeterFreq`; `Con1Freq` (`v2_legacy`) or `OutFreq` (`v2`) as the programmed clock |
| `GPU SEGMENT` / `GPU SEGMENT` | `SegmentID`, `WorkingOPPNum` |
| `GPU LIMITC` / `PPM CEILING` | `CeilingIndex` / `LimitIndex`, `Limiter` |
| `GPU LIMITF` / `PPM FLOOR` | `FloorIndex` / `LimitIndex`, `Limiter` |
| `COMMON STATUS` / (none) | `DVFSState` (hex) |

The fixed-point read-back: `fix (?:GPU )?OPP index: (-?\d+)` gives the index; a line containing `disabled` means -1; anything else is "unknown".

What each reading proves: `current_freqency`, `[GPU-OPP]` and `opp_logs` are the index the driver committed, not a measurement. `Con1Freq` is computed from the PLL register (what the hardware was programmed to). `FmeterFreq` is measured by the clock meter against the 26 MHz reference, post divider included, in kHz, with a step of at most about 0.1 MHz **[device: that it reads within 1 % of `Freq` at an unpinned point]**. `DVFSState` bit `0x4` (`DVFS_FIX_OPP`) is set while a fixed point is in force; while it is set, gpufreq skips every commit with another key (`__gpufreq_generic_commit_gpu`: `g_dvfs_state & ~key`), so neither GED nor the thermal and battery limiters move the clock.

Pin methods, tried in the order of `plan["pin_methods"]["H"]`:

- `fix` (first for `pin`): working index of the wanted kHz in the table (exact match, else `ConditionError("no_such_point")`); write it to `fix_target_opp_index`; read back within `readback_wait_s`; then `gpufreq_status` must show `[GPU-OPP] Index` equal to it and `DVFSState` with bit `0x4`. Release: write `-1`, read back `disabled`. This stops the vendor's scaling, so no other writer of the vendor's limits can move the clock; it also stops the thermal limiters, which is why 5.6 has its own safety stop.
- `ged`: write the index to both `custom_boost_gpu_freq` and `custom_upbound_gpu_freq`; release with the first-line values read before (fallback 999 and 0).
- `ged_floor` (first for `top`): write 0 to `custom_boost_gpu_freq` only; release as above. `fix` with index 0 is its fallback.

### 5.3 Stack K clock

| What | File | Format |
|---|---|---|
| Table, now, range | `<devfreq>/available_frequencies`, `cur_freq`, `min_freq`, `max_freq`, `governor` | Hz. `min_freq` and `max_freq` read the effective range (limits of the driver and of heat included; the lowest never reads above the highest). |
| Time per point | `<devfreq>/trans_stat` | header lines, then rows `[*] <Hz>: <count>… <time ms>`; the last number of a row is the time. Do not use the `*`. Time counts while the GPU is powered. `Not Supported.` or an empty read are possible. |
| Limit parameter | `/sys/module/panfrost/parameters/devfreq_max_mhz` | read only by the kit |
| Profiling | `/sys/bus/platform/devices/13000000.gpu/profiling` | `0`/`1` |
| Per client | `/proc/<pid>/fdinfo/<n>` with `drm-driver:\tpanfrost` | `drm-client-id:\t<n>`, and only while profiling is on `drm-engine-fragment:\t<n> ns`, `drm-cycles-fragment:\t<n>`, `drm-engine-vertex-tiler`, `drm-cycles-vertex-tiler`; always `drm-maxfreq-fragment:\t<n> Hz`, `drm-curfreq-fragment:\t<n> Hz`. Engine time and cycles are taken at the same two moments of every job (submit and completion in the interrupt thread), so their ratio is the GPU clock even though each includes the interrupt latency. They count only jobs that start while profiling is on. |

`cur_freq` and `trans_stat` are what devfreq committed; `trans_stat` counts time only while the device is not suspended (the governor stops with runtime suspend), so its "time" is powered time.

- `devfreq` pin: the wanted frequency must be in the table and not above `max_freq` now, else `ConditionError("above_limit")`: the kit never raises the driver's limit. Write it to `max_freq` and to `min_freq`. Release: write 0 to `max_freq` (no user limit), then run `/usr/libexec/t70pro/gpu-floor` (it applies the stored floor setting; a value read from `min_freq` is the effective one and must not be written back); when that script is missing write 0 to `min_freq`.
- `devfreq_floor` (`top`): write the table's highest frequency to `min_freq`; release as above.
- `as_is`: nothing.

### 5.4 Clock evidence per step (both stacks)

- Time at each frequency over the counted part: difference of two reads of `opp_logs` (H) or `trans_stat` (K), the first at `timed_start` (at `go` when that mark never comes), the second at the end. `tis_kind` = `active_ms` (H), `powered_ms` (K). When the file is not supported: `tis_kind` = `samples`, built from the 1 Hz samples of the current frequency.
- `share_at_pinned`, `share_at_top` = share of that time at the pinned / the top frequency.
- Measured clock: H: `gpufreq_status` read once, 1.5 s after `preroll_start` (at `timed_start` when that comes first), while the untimed scene keeps the GPU powered: `measured_hz` = `FmeterFreq` × 1000, `measured_kind` `fmeter`; `programmed_hz` = `Con1Freq` × 1000; `dvfs_state` from the same read. `FmeterFreq` 0 (GPU off at that moment, or the meter module absent) gives `measured_hz` null and flag `fmeter_zero`, never a void by itself. The status read at the end of the step gives `dvfs_state_end`. K with profiling on: difference of `drm-cycles-fragment` over difference of `drm-engine-fragment` of the workload's own client between `timed_start` and its last sample, times 1e9, `measured_kind` `cycles`. Else null.
- These are the only measurements of the clock; `share_at_pinned` from `opp_logs` or `trans_stat` shows the driver's own committed point over the counted part, which is what the review's "99 % of active time" rule asks for, and the measured clock is what shows that the committed point is the real one.

### 5.5 Floors and switches

- CPU floor: for every `/sys/devices/system/cpu/cpufreq/policy*`: write `cpuinfo_max_freq` to `scaling_min_freq`; release with the value read before.
- DRAM floor: highest of `/sys/class/devfreq/mtk-dvfsrc-devfreq/available_frequencies` to `userspace/set_freq`; release with the value read before, 0 when that read `undefined`.
- Thermal guard, required before a CPU floor: a process named `thermal_core` exists (or `getprop init.svc.thermal_core` says `running`) and the first number of `/sys/kernel/thermal/ttj` is within 50000..125000. Otherwise `ConditionError("thermal_guard")` and nothing of the condition is applied.
- `k_profiling` (K only): write the wanted value to `profiling`; release with the value read before.
- `h_job_trace` (H only, `jobtrace.py`), when the condition sets it to 1:
  - tracefs: `/sys/kernel/tracing`, else `/sys/kernel/debug/tracing`; it must contain `events/mali/mali_job_slots_event` (the kbase module defines it when built with gator support, which the built module is **[device: the event exists on the tablet]**). Missing: nothing is applied, `active` false, preflight warning `no_job_trace`.
  - Apply: state entry `{"id": "trace.instance", "kind": "rmdir", "path": "<tracefs>/instances/t70pro-gpu-bench"}`, then `mkdir` of that instance (an existing one from an unclean stop was removed by `restore_all()` first), then a poll up to `readback_wait_s` for `events/mali/mali_job_slots_event/enable` inside it (tracefs makes it at once; the fake root's emulator makes it on its next tick), then in the instance: `trace_clock` ← `mono` (timestamps on `CLOCK_MONOTONIC`, the clock of `time.monotonic()`), read back. The event stays disabled between steps. The instance is private: the global trace buffer and other instances are not touched.
  - Per step (`begin(pid)`): `events/mali/mali_job_slots_event/filter` ← `tgid != <workload pid> && tgid != 0` (the launcher's pid is the program's tgid; stop events carry no context and therefore tgid 0), an empty write to the instance's `trace` file clears it, then `events/mali/mali_job_slots_event/enable` ← `1`. At `Probe.end()`: `enable` ← `0`, then the instance's `trace` file is read and copied to `jobs.txt`.
  - Line format: `… <seconds>.<micro>: mali_job_slots_event: gpu=<n> event=<e> tgid=<t> pid=<p> job_id=<j>`. A job start has `e >> 24 == 1` (`GATOR_JOB_SLOT_START`, slot in bits 16-23). Only starts inside the counted window count. A line `CPU:<n> [LOST <k> EVENTS]` sets flag `job_trace_lost`.
  - Release: the state entry (`paths.rmtree_instance`). The event fires once per job and the filter drops the workload's events in the kernel, so what the workload pays is the filter check per job; its cost is measured as the condition pair B/BN on H (7.1).
- Every write: state entry first, then the write, then a read-back polled up to `readback_wait_s`; a mismatch is `ConditionError("readback")` after undoing what the condition already applied. (The per-step filter writes of `h_job_trace` live inside the kit's own instance and need no entry of their own: removing the instance undoes them.)

### 5.6 Sampler

One thread, period `sampler.period_s`, monotonic clock, started by `begin()`. `sampler.csv`: header once, then one row per tick; columns fixed at the start from what exists:

`t_mono,t_wall,mark,gpu_hz,gpu_index,gpu_load,gpu_min_hz,gpu_max_hz,is_gpu_limit,is_cpu_limit,core_mask,cpu_busy,big_busy,pol<N>_khz…,dram_hz,dram_rate,temp:<zone type>…,cool:<type>:<n>…,bat_pct,bat_temp,bat_ua,bat_status,display,panel_fb,proc_state,proc_cpu_ms,proc_gpu_ns,proc_gpu_cycles,shell_cpu_ms,shell_gpu_ns,others_gpu_ns,kit_cpu_ms,units`

- `mark` holds the name of a mark made since the last row.
- Empty cell = not readable. A file that fails once stays in the header.
- GPU: H `current_freqency`, `gpu_utilization`, `/sys/kernel/thermal/is_gpu_limit`; K `cur_freq`, `min_freq`, `max_freq` (`is_gpu_limit` is not sampled on K: it cannot read 1 there).
- Thermal: `type` and `temp` of every `/sys/class/thermal/thermal_zone*`; `type` and `cur_state` of every `cooling_device*`; `/sys/kernel/thermal/is_cpu_limit`, `dram_data_rate`.
- CPU: `/proc/stat` (all CPUs, and the CPUs of the policy with the highest `cpuinfo_max_freq`), `scaling_cur_freq` per policy.
- Battery: `/sys/class/power_supply/*` with `type` `Battery`.
- Display: `brightness` of `/sys/class/backlight/*` (or `/sys/class/leds/lcd-backlight`): 1 when above 0.
- `panel_fb` (only with `panel_probe`): from `/sys/kernel/debug/dri/*/state`, the `fb=` ids of the planes that have a CRTC, as one string. **[device: whether the file exists and changes per frame on both stacks]**
- Process: `/proc/<pid>/stat` state letter and user+system time; on K the workload's own `drm-engine-fragment` and `drm-cycles-fragment`. The DRM descriptors of a process are looked up at the start and every 10 ticks, not every tick.
- Shell: sum of user+system time of the shell processes; on K the sum of `drm-engine-fragment` over the shell's panfrost clients (one per `drm-client-id`).
- Other GPU clients (K, profiling on): the sum of `drm-engine-fragment` over every panfrost client that is neither the workload's nor the shell's (`others_gpu_ns`), from the same descriptor scan. On H the job trace gives the same per process at the end of the step (5.5), not per tick.
- Kit: user+system time of the runner process plus that of its waited-for children (`/proc/self/stat` fields 14-17) as `kit_cpu_ms`; the evidence subtracts it from the CPU busy time before `other_share` is formed, so the sampler and the `systemctl` calls are not counted as background load.
- Units: at `begin()`, every `sampler.units_every_s` (10 s) and at `end()`, `systemctl show '*.service' -p Id -p NRestarts -p ActiveEnterTimestampMonotonic -p ActiveState` of the system manager and, as the session user, of the user manager. Units named `t70pro-gpu-bench*` are left out. A unit restarted when its `NRestarts` grew, or when its `ActiveEnterTimestampMonotonic` lies inside the step. The `units` cell holds the names that restarted since the previous snapshot, empty otherwise. Begin and end snapshots alone find every restart (both values only grow); the periodic ones say when.
- The sampler writes `gpu-before.txt` at the start and `gpu-after.txt` at the end (H: `gpufreq_status`, `limit_table`, `opp_logs`; K: the devfreq files and `trans_stat`).
- Safety stop: a pin that switches the vendor's scaling off, and a CPU floor, also keep the vendor's heat limits from lowering the clock. While a condition other than `as_is` is applied, a sample of `gpu1`, `gpu2` or `soc_max` at or above `void_rules.release_temp_c` (85) makes the sampler call `release()` at once (everything back to its starting value) and sets `thermal.released` in the evidence; the step is void (`over_temperature`, with `stop_block`).

### 5.7 Preflight and gates

Preflight (`fail` stops the run with exit 4 unless `--force`; `warn` is recorded):

| code | level | Check |
|---|---|---|
| `not_root` | fail | euid 0 (not checked on a fake root) |
| `battery_low`, `no_external_power` | fail | capacity ≥ `preflight.battery_min_percent`; status `Charging` or `Full` |
| `perf_max_on` and other `preflight.must_be_absent` paths | fail | `/run/t70pro/perf-max` exists: the tablet is not in its shipped state |
| `must_not_match` | fail | each `preflight.must_not_match` entry: its command's output matches the pattern (default: `waydroid status` says the session runs) |
| `display_off` | fail | brightness 0 |
| `unit_restarting` | fail | a service restarted within `gates.restart_quiet_s` (named) |
| `not_idle` | fail | the idle gate below does not open within `gates.idle_wait_max_s`; the ten busiest processes are named. A tablet that never comes to rest is found here, not after hours of closed gates |
| `safe_point` | fail, exit 5 | K: the kernel log already has a safe-point line |
| `clock_files` | fail | the stack's table is not readable or its pin file not writable |
| `thermal_guard` | warn | the guard of 5.5 does not hold (conditions with a CPU floor will be skipped) |
| `no_panel_probe`, `no_time_in_state`, `profiling_missing`, `no_job_trace` | warn | the weaker evidence that will be used |

Gate before every step, result `{"ok", "waited_s", "idle": {...}, "heat": {...}, "units": {...}, "display_on", "top": [ten busiest "pid comm share"], "fail": [...], "flags": [...], "stop_boot"}`:

- Idle: over a sliding window of `gates.idle_window_s` (15 s): total CPU busy share (user, nice, system, irq, softirq; not iowait) below `gates.idle_total_max` (0.05) and every big core idle at least `gates.idle_big_core_min_idle` (0.95). Wait up to `gates.idle_wait_max_s` (120 s). Not reached: `ok` false, `fail` `idle`. Three gates in a row closed for `idle`: `stop_boot`.
- Shell at rest (only when `offscreen`): the shell's CPU share over the same window at or below `void_rules.shell_cpu_share_max`; else `ok` false, `fail` `shell_busy`.
- Heat: zone `gpu2` and the hottest zone matching `gates.cpu_zone_regex` at or below their value at the first gate of this boot plus `gates.heat_delta_c` (3). Wait up to `gates.heat_wait_max_s` (180 s). Not reached: the step runs, flag `warm_start`.
- Units: the snapshot of 5.6 for the system manager and, as the session user, `--user` (kit units left out). A service whose `NRestarts` grew, or whose `ActiveEnterTimestampMonotonic` lies, within the last `gates.restart_quiet_s` (60 s): wait for a quiet period; after `gates.idle_wait_max_s` `ok` false, `fail` `units`. The same unit in three gates in a row: `stop_boot`.
- Display on, when known: else `ok` false, `fail` `display`.

### 5.8 Kernel log

`kmsg.py` reads `/dev/kmsg` (non-blocking; records `prio,seq,usec,flags;text`; a regular file on a fake root) from the oldest record, drops what its sequence number says it has, and on H appends every record to `<boot>/kernel.log`, synced every 5 s, up to 64 MiB. Per step it hands the records since `begin()`; those matching `kernel_patterns.interest` go to `kernel.txt`. `kernel_findings()` applies `kernel_patterns.gpu_error` (within the interesting lines) and `kernel_patterns.safe_point`.

### 5.9 State file and restore

`run_dir()/applied.json`, replaced atomically on every change: `{"schema": 1, "boot_id": …, "runner_pid": …, "entries": [ … ]}`. Entry kinds:

```json
{"id": "gpu.fix",      "kind": "write",   "path": "/proc/gpufreqv2/fix_target_opp_index", "value": "-1", "expect": "disabled"}
{"id": "gpu.min_freq", "kind": "command", "argv": ["/usr/libexec/t70pro/gpu-floor"], "fallback": {"kind": "write", "path": "…/min_freq", "value": "0"}}
{"id": "display",      "kind": "kill",    "pid": 1234, "starttime": 98765}
{"id": "unit.17",      "kind": "user_unit", "unit": "t70pro-gpu-bench-17-a1.service", "uid": 32011}
{"id": "trace.instance", "kind": "rmdir",   "path": "/sys/kernel/tracing/instances/t70pro-gpu-bench"}
```

`rmdir` restores by `paths.rmtree_instance(path)`; a path that does not exist is restored already.

`restore_all()`: a file of another boot id is deleted (its settings ended with that boot); otherwise entries newest first; an entry is removed when its restore succeeded; failures are returned with the path and both values. It is called at every start, by `release()`, on every signal and by `restore`. `paths` in entries are stored without the root prefix.

### 5.10 Evidence and void rules

`Probe.end()` returns (windows are the counted part: `timed_start` to the end; `go` to the end when the mark never came, with flag `no_timed_start`):

```json
{"window": {"go_mono": 0, "timed_start_mono": 0, "end_mono": 0, "counted_s": 0, "flags": []},
 "gpu": {"top_hz": 0, "pinned_hz": null, "method": "as_is", "tis_kind": "active_ms", "tis_ms": {"1003000000": 0},
         "share_at_pinned": null, "share_at_top": 0.0, "measured_hz": null, "measured_kind": null,
         "programmed_hz": null, "dvfs_state": null, "dvfs_state_end": null,
         "cur_hz_min": 0, "cur_hz_max": 0, "load_mean": null,
         "limit": {"ceiling_index": 0, "ceiling_limiter": null, "ceiling_limiter_name": null, "is_gpu_limit_max": 0, "max_hz_min": null, "cooling_max": {"<type>": 0}},
         "cores": {"mask": "0x5", "changed": false}},
 "cpu": {"is_cpu_limit_max": 0, "cooling_max": {}, "busy_share": 0.0, "workload_share": 0.0, "other_share": 0.0},
 "dram": {"hz_min": 0, "hz_max": 0, "rate_min": null, "rate_max": null},
 "thermal": {"start_c": {}, "max_c": {}, "released": false, "battery": {"percent": 0, "status": "", "temp_c": 0, "current_ua": 0}},
 "shell": {"pids": {}, "gpu_kind": "engine_ns", "gpu_ns": null, "gpu_share": null, "jobs": null, "jobs_per_s": null,
           "cpu_ms": 0, "cpu_share": 0.0, "panel_fb_changes": null, "panel_samples": 0, "frames": null},
 "gpu_others": {"kind": "engine_ns", "share": null, "jobs_per_s": null, "lost": false,
                "top": [{"pid": 0, "comm": "", "value": 0}]},
 "process": {"states": "RRSR", "stopped": false, "cpu_ms": 0},
 "units": {"restarted": [{"unit": "", "scope": "system", "n_restarts": [0, 1]}]},
 "kernel": {"lines": 0, "gpu_errors": [], "safe_point": false},
 "display": {"on_min": 1},
 "sampler": {"rows": 0, "late_ticks": 0}}
```

Shares of CPU are of all CPUs together, except `shell.cpu_share`, which is of one CPU. `other_share` = busy share minus the workload's and minus the kit's own (`kit_cpu_ms`). `shell.gpu_kind` and `gpu_others.kind`: `engine_ns` (K, profiling on: `gpu_ns` and `share` filled), `jobs` (H, job trace active: `jobs`, `jobs_per_s` filled; `jobs_per_s` = job starts in the counted window over its length), or null (neither: only the indirect readings exist). `gpu_others.top` lists up to five processes by value.

`judge()` (thresholds from `plan["void_rules"]`):

| rule | Void when |
|---|---|
| `clock_not_held` | `pinned_hz` set and `share_at_pinned` < `clock_share_min` (0.99); or method `fix` and `dvfs_state_end` known without bit `0x4` |
| `clock_unverified` | `pinned_hz` set and no time at any frequency was recorded |
| `clock_measured_off` | `pinned_hz` and `measured_hz` set and they differ by more than `clock_measured_tolerance` (0.01) |
| `gpu_thermal_limit` | a cooling device matching `gpu_cooling_regex` above 0; or H: `is_gpu_limit_max` 1, or a ceiling below the top (`ceiling_index` > 0) whose limiter name (the `[name]` column of `limit_table` for that limiter id) matches `gpu_limiter_regex`; or K: `max_hz_min` below the block's `limit_hz`. A ceiling the kit's own `ged` pin made, or one of the vendor's scenario limiter, is not this rule's: the clock rules cover it |
| `over_temperature` | `thermal.released` (with `stop_block`) |
| `cpu_thermal_limit` | `is_cpu_limit_max` 1, or a cooling device matching `cpu_cooling_regex` above 0 |
| `gpu_cores_changed` | H: the in-use core mask changed |
| `shell_drawing` | `offscreen` and one of: `gpu_share` > `shell_gpu_share_max` (0.005); `jobs_per_s` > `shell_jobs_per_s_max` (4.0); `cpu_share` > `shell_cpu_share_max` (0.03); `panel_fb_changes` > `panel_fb_changes_max` (1). With `gpu_kind` null and no rule hit, the result gets flag `shell_reading_indirect` (compare treats it by `stats.indirect_shell_ok`, 6.5) |
| `gpu_background` | `gpu_others.share` > `other_gpu_share_max` (0.005), or `gpu_others.jobs_per_s` > `other_gpu_jobs_per_s_max` (4.0); or `gpu_others.lost` (events lost: the count is unknown) |
| `background_load` | `other_share` > `other_cpu_share_max` (0.06) |
| `unit_restarted` | `units.restarted` not empty |
| `process_stopped` | a sample of the workload in state `T` |
| `kernel_gpu_error` | `kernel.gpu_errors` not empty |
| `gpu_safe_point` | `kernel.safe_point` (with `stop_boot`) |
| `display_off` | `display.on_min` 0 |

How "the shell drew during the step" is read (every reading is recorded in every step; the rule uses all that exist):
- **K, profiling on** (conditions A, B, S*): growth of the shell process's `drm-engine-fragment` over the counted part, as a share of its length (`gpu_share`). Exact: it is the GPU time of the shell's own jobs.
- **H, job trace active** (conditions A, AT, B, S*): job starts of the shell processes (`lomiri`, `lomiri-system-c`) in the counted window, per second (`jobs_per_s`), from kbase's `mali:mali_job_slots_event` in the kit's tracefs instance (5.5). Exact as to whether the shell submitted GPU work, and how often; a Lomiri frame is at least two jobs (vertex-tiler and fragment), so the threshold of 4 per second admits about two shell frames per second, the same order as K's 0.5 % (two to three full-screen shell frames per second). **[device: the event exists and fires with the shell's tgid]**. When the instance cannot be made (no tracefs, no event), the step has only the indirect readings below and says so.
- **Both, always** (indirect): CPU time of the shell processes over the counted part (`cpu_share`), and the number of 1 Hz samples at which the planes' frame buffer ids in `/sys/kernel/debug/dri/*/state` changed (`panel_fb_changes`) **[device: that the file exists and its `fb=` ids change with each commit on both stacks]**. A shell that animates for the whole step moves both; a single redraw moves neither above its threshold.
- **Conditions BN** (instruments off on both stacks): indirect readings only. BN results feed within comparisons only, never a verdict.
- Whether a result with only indirect readings is admitted into a verdict is an owner decision (10, item 6); the default admits it and the report marks every such line "shell idleness: indirect".

---

## 6. Steps (owner: steps)

### 6.1 glmark2

```
<binary> --off-screen -s <size> --frame-end finish \
  --visual-config red=8:green=8:blue=8:alpha=8:buffer=32:depth=24:stencil=0:samples=0 \
  --results fps:cpu:shader -f <step_dir>/benchmarks.txt
```

- `binary` from the spec (`glmark2-es2-wayland`; `glmark2-es2-drm` for the trend). Without `"offscreen": true` in the spec `--off-screen` and `--frame-end` are left out.
- `benchmarks.txt` (through `Command.files`; glmark2 takes every non-empty line as a benchmark, so no comments): line 1 `<preroll>:duration=<preroll_s>`, then every scene of the list as `<scene>:duration=<duration_s>`.
- The untimed first scene gives the vendor's governor time to reach its frequency inside the same process; it is dropped by position.
- Parser, from `stdout.txt` only (the program runs as the session user and the record directory is root's; the output carries the same numbers as its results file): `GL_VENDOR:`, `GL_RENDERER:`, `GL_VERSION:`, `Surface Config:`, `Surface Size:`; scene lines `[<scene>] <options>: FPS: <n> FrameTime: <x.xxx> ms (User: … ms, System: … ms) CpuBusy: <n>% ShaderCompTime: <x> ms`, and the endings ` Unsupported` and ` Set up failed`.
- The value of a scene is its frame time, never `FPS` (a ceiling) and never the score. The frame time has three decimals: `t` ms stands for [t − 0.0005, t + 0.0005], so `fps_lo = 1000 / (t + 0.0005)`, `fps_hi = 1000 / (t − 0.0005)`.
- Scenes are matched to the list by position; the count must be list + 1, else `ok` false.
- `preroll_start` = `^\[`; `timed_start` = `^\[.*FrameTime: ` (glmark2 writes and flushes `[scene] options:` when a scene starts and completes the line with a flush when the scene ends: upstream `src/libmatrix/log.cc`, copy in `kit/upstream/glmark2-log.cpp`. The first complete scene line is the end of the untimed scene).
- Flag `swap_interval_not_set` for the line `Failed to set swap interval`.

### 6.2 vkmark

```
vkmark --winsys <winsys> -s <size> -p <present> --pixel-format <pixel_format> \
  -b <preroll>:duration=<preroll_s> -b <scene>:duration=<duration_s> …
```

- Never `-d` in a counted run: with it vkmark loads the validation layer when one is installed and adds a debug messenger (upstream `src/vulkan_state.cpp`, copy in `kit/upstream/`). `inventory_commands()` returns one untimed probe per distinct (`wsi`, `winsys`, `pixel_format`, `present`) of the plan's vkmark workloads: `vkmark --winsys <winsys> -s 64x64 -p <present> --pixel-format <pixel_format> -d -b clear:duration=0.5` with that variant's `env`, named `vkmark-surface-<wsi>-<winsys>`. Its `Available surface format` lines list what the surface offers, and its `Selected swapchain format` line shows the format vkmark took. vkmark turns an unknown `--pixel-format` spelling into "choose the best" without a message (upstream `src/options.cpp` `parse_pixel_format`), and a counted run without `-d` does not print the format it used, so this probe is the only record that the named format is the one drawn into.
- `inventory_commands()` also returns the probe's expected format, so the inventory's `result.json` holds per probe `{"name", "named": "B8G8R8A8_SRGB", "selected": "B8G8R8A8_SRGB" | null, "available": [...], "rc"}`. Format names compare after removing `_` and upper-casing, as vkmark does; vulkan-hpp prints `eB8G8R8A8Srgb`, which compares after also dropping a leading `e`.
- `wsi` of the spec selects `Command.env` from `plan["wsi_env"]`: `shipped` → `{}`, variant `wsi=shipped`; `equal` → `{"MESA_VK_WSI_DEBUG": "sw,linear"}`, variant `wsi=sw,linear`.
- Parser: `Vendor ID:`, `Device ID:`, `Device Name:`, `Driver Version:`; scene lines `[<scene>] <opt>=<val>:…: FPS: <n> FrameTime: <x.xxx> ms`; ` Failed with exception: …`; `Skipping benchmark with invalid scene name`.
- vkmark prints whole frames per second and derives its frame time from that number: a value n stands for [n, n + 1). `fps_lo = n`, `fps_hi = n + 1`, `frame_ms` null.
- `preroll_start` = `^\[`; `timed_start` = `^\[.*FPS: `.
- `surface` = size, the named pixel format and present mode.

### 6.3 Scene lists

Format of a list file: one scene per line as the program takes it, without a duration; `#` lines and empty lines are ignored. The line itself is the scene's key in every record and report.

The two default lists below were checked against upstream at the packaged tags; the upstream files are in `kit/upstream/glmark2-default-benchmarks.h` and `kit/upstream/vkmark-default_benchmarks.cpp`. Copy the strings from there, in that order.

- `glmark2-default.txt`: the program's own default list (33 lines; upstream `src/default-benchmarks.h` at 2023.01): `build:use-vbo=false`, `build:use-vbo=true`, `texture:texture-filter=nearest|linear|mipmap`, `shading:shading=gouraud|blinn-phong-inf|phong|cel`, `bump:bump-render=high-poly|normals|height`, `effect2d:kernel=0,1,0;1,-4,1;0,1,0;`, `effect2d:kernel=1,1,1,1,1;1,1,1,1,1;1,1,1,1,1;`, `pulsar:quads=5:texture=false:light=false`, `desktop:windows=4:effect=blur:blur-radius=5:passes=1:separable=true`, `desktop:windows=4:effect=shadow`, three `buffer:update-fraction=0.5:update-dispersion=0.9:columns=200:update-method=map|subdata|map:interleave=false|false|true`, `ideas:speed=duration`, `jellyfish`, `terrain`, `shadow`, `refract`, `conditionals:vertex-steps=0|0|5:fragment-steps=0|5|0`, `function:fragment-steps=5:fragment-complexity=low|medium`, `loop:vertex-steps=5:fragment-steps=5:fragment-loop=false`, `loop:…:fragment-uniform=false`, `loop:…:fragment-uniform=true`. Take the exact spellings from upstream.
- `glmark2-subset.txt` (12): `build:use-vbo=true`, `texture:texture-filter=linear`, `shading:shading=phong`, `bump:bump-render=normals`, `effect2d:kernel=1,1,1,1,1;1,1,1,1,1;1,1,1,1,1;`, `pulsar:quads=5:texture=false:light=false`, `desktop:windows=4:effect=blur:blur-radius=5:passes=1:separable=true`, `desktop:windows=4:effect=shadow`, `buffer:update-fraction=0.5:update-dispersion=0.9:columns=200:update-method=map:interleave=true`, `jellyfish`, `terrain`, `refract`.
- `glmark2-sweep.txt` (2, fill-bound): the 5x5 `effect2d` line and the `desktop` blur line.
- `vkmark-default.txt`: the program's own default list (upstream `src/default_benchmarks.cpp` at 2025.01; 13 lines: `vertex:device-local=true|false`, `texture:anisotropy=0|16`, `shading:shading=gouraud|blinn-phong-inf|phong|cel`, `effect2d:kernel=edge|blur`, `desktop`, `cube`, `clear`). Take the exact spellings from upstream.
- `vkmark-sweep.txt` (2): `effect2d:kernel=blur`, `desktop`.

A name the real program does not know shows as a missing scene (`ok` false); the VM check finds that before a device round.

### 6.4 Renderer check and statistics

Renderer (`base.py`), patterns from `plan["expected"]`: the renderer or device name matches `software` → void `software_renderer` (not on stack `X`); it does not match the stack's pattern → void `unexpected_renderer`.

Statistics (`stats.py`). A value is an interval `[lo, hi]` of frames per second.

For one side with n values: `x_i = ln(sqrt(lo_i * hi_i))`, `m = mean(x)`, `m_lo = mean(ln lo)`, `m_hi = mean(ln hi)`, `s2` = sample variance of x (n − 1).

For K against H with boot term δ (below):

```
d    = m_K − m_H            d_lo = m_lo_K − m_hi_H          d_hi = m_hi_K − m_lo_H
a = s2_H / n_H   b = s2_K / n_K   se = sqrt(a + b + δ²)
df = (a + b)² / (a²/(n_H − 1) + b²/(n_K − 1))    when a + b > 0, else n_H + n_K − 2
t  = T95[largest table key ≤ floor(df)]           (df below 1 counts as 1)
L  = exp(d_lo − t·se)       U = exp(d_hi + t·se)       ratio = exp(d)
PASS when L ≥ margin · FAIL when U < margin · else UNDECIDED
```

The bound takes the worst ends of the intervals, so values that are equal after rounding still give a width.

`T95` (one-sided 95 %): 1: 6.314, 2: 2.920, 3: 2.353, 4: 2.132, 5: 2.015, 6: 1.943, 7: 1.895, 8: 1.860, 9: 1.833, 10: 1.812, 11: 1.796, 12: 1.782, 13: 1.771, 14: 1.761, 15: 1.753, 16: 1.746, 17: 1.740, 18: 1.734, 19: 1.729, 20: 1.725, 21: 1.721, 22: 1.717, 23: 1.714, 24: 1.711, 25: 1.708, 26: 1.706, 27: 1.703, 28: 1.701, 29: 1.699, 30: 1.697, 40: 1.684, 60: 1.671, 120: 1.658, then 1.645.

Rules of use:
- Values: the valid results of a key's repetitions (one per repetition: its last valid attempt). Fewer than `stats.min_valid` (3) on a side: no bound.
- Scene set of a workload: scenes `ok` in every valid result of both sides. A scene `ok` in H and not in K is listed as FAIL "does not run in K"; one not `ok` in H is listed as "does not run in H" and left out.
- Suite value of a repetition: geometric mean over the scene set, ends with ends.
- Boot term δ of a workload: `m(second) − m(first)` of the suite value, where `first` and `second` are the (boot, condition) pairs of the comparison's `bracket` (6.5). Its absolute value above `stats.bracket_tolerance` (0.01): UNDECIDED "the two H boots differ by x %". Fewer than `min_valid` values on either bracket side: δ = 0 and the line is marked provisional.
- The same δ is used for the workload's scene lines.
- Suite verdict: the rule on the suite values; then FAIL when a scene is FAIL with a ratio of medians below `stats.scene_floor` (0.95), and FAIL when a scene does not run in K.
- The number of repetitions is the plan's. Nothing is added after looking at a result.
- Position word beside every bound: `ahead` (L > 1), `behind` (U < 1), `level`.

### 6.5 Comparisons and verdicts (`compare.py`)

`plan["comparisons"]` entries are of two kinds:

- `"kind": "cross"`: `h` and `k` name (boot, condition); every workload present on both sides is paired with itself. Optional `bracket`: `{"first": [boot, condition], "second": [boot, condition]}`, the two H measurements whose difference is δ. `role`: `verdict` or `beside`.
- `"kind": "within"`: `a` and `b` name (boot, condition, workload); the ratio a/b with its bounds, no verdict (the WSI effect, the cost of the instruments, the clock sweep).

Before any ratio the two sides must agree, else the line is VOID "not comparable: <what>": kind, binary, size, scene list, `variant`, parsed `surface`, uclamp read-back, and for conditions that pin: `pinned_hz`, CPU floor applied or not, DRAM floor applied or not. A ratio across WSI variants is never formed. For vkmark items, the inventory probe of each side's boot for that item's (`wsi`, `winsys`, `pixel_format`, `present`) must show `selected` equal to `named`; otherwise VOID "format not as named: <selected>" (no probe result: VOID "format not recorded").

Shell readings at compare time: a result with flag `shell_reading_indirect` enters a bound only when `stats.indirect_shell_ok` is true; the line then carries "shell idleness: indirect (H|K|both)". When false, such results count as void with rule `shell_unverified`.

Verdict of a cross line: PASS, FAIL, UNDECIDED by 6.4; VOID when not comparable, when a side has fewer than `min_valid` valid results (with the count of void and failed ones and their rules), or "does not run in H". K with no result that ran while H has: FAIL "does not run in K". A workload with `"judged": false` gets its numbers and `-` as verdict.

Special rules:
- `vk-*-shipped`: never judged; printed with "as shipped: the H side includes the wrapper's presentation path".
- `vk-*-equal`: judged only when the within comparison "equal against shipped" on H shows an effect: its bounds lie outside [1 − `stats.wsi_effect_min`, 1 + `stats.wsi_effect_min`] on one side. Otherwise UNDECIDED "no sign that the H side follows MESA_VK_WSI_DEBUG", unless `stats.vk_equal_trust` is true.
- The "as shipped" result of a workload combines the comparisons `as-shipped` and `as-shipped-top` (H held at its top): FAIL when either is FAIL; PASS when both are PASS; VOID when `as-shipped` is VOID; else UNDECIDED. With `stats.require_h_top` false only `as-shipped` counts.
- Every line of a comparison whose sides have different `limit_hz` carries "limit differs: H <x> MHz / K <y> MHz" and both `share_at_top` values.

`--rejudge`: recompute every result's voids from its stored `evidence`, `kernel.txt` and `parsed` with the thresholds and patterns of the plan given (`--plan`, else the round's), without touching the records; the report says that it is re-judged and with which plan checksum.

### 6.6 `REPORT.txt`

Plain text, 100 columns, in this order: (1) round, plan checksum, the boots with stack, chip, kernel and image version, whether the bracket exists; (2) conditions that differed between the boots (start temperatures, brightness, uclamp, limits, renderer strings, pin methods, profiling); (3) summary: per workload the "as shipped" result and the equal-clock result; (4) per comparison a table `workload | variant | size | nH nK | median H | median K | ratio | L | U | verdict | notes`, then its scene lines; (5) within comparisons; (6) clock sweep: frames per second against frequency per stack and the K/H ratio at each point; (7) every void, failed, skipped and interrupted step with its rules; (8) counts per verdict. `report.json` holds the same numbers.

---

## 7. The run plan

### 7.1 `D/plan.json` (runner writes exactly this)

```json
{
 "schema": 1, "name": "parity", "user": "auto", "uclamp_min": 410,
 "sampler": {"period_s": 1.0, "sync_s": 5.0, "units_every_s": 10},
 "readback_wait_s": 0.5, "attempts_max": 3,
 "stats": {"margin": 0.98, "scene_floor": 0.95, "bracket_tolerance": 0.01, "min_valid": 3,
           "require_h_top": true, "vk_equal_trust": false, "wsi_effect_min": 0.01, "indirect_shell_ok": true},
 "gates": {"idle_window_s": 15, "idle_total_max": 0.05, "idle_big_core_min_idle": 0.95, "idle_wait_max_s": 120,
           "heat_delta_c": 3, "heat_wait_max_s": 180, "cpu_zone_regex": "^cpu_(big|little)",
           "restart_quiet_s": 60, "cross_boot_temp_c": 3, "cross_boot_wait_max_s": 600},
 "void_rules": {"clock_share_min": 0.99, "clock_measured_tolerance": 0.01,
                "shell_gpu_share_max": 0.005, "shell_jobs_per_s_max": 4.0, "shell_cpu_share_max": 0.03,
                "panel_fb_changes_max": 1, "other_gpu_share_max": 0.005, "other_gpu_jobs_per_s_max": 4.0,
                "other_cpu_share_max": 0.06, "release_temp_c": 85,
                "gpu_cooling_regex": "(?i)gpu|mali|devfreq", "cpu_cooling_regex": "(?i)cpu",
                "gpu_limiter_regex": "(?i)therm|batt|pbm|oc"},
 "kernel_patterns": {"interest": "(?i)panfrost|13000000\\.gpu|mali|kbase|gpufreq|\\bged\\b|mfg|t70pro-gpu-bench",
                     "gpu_error": "(?i)fault|timeout|timed out|job .*fail|reset",
                     "safe_point": "MFGPLL is at|divided down"},
 "expected": {"software": "(?i)llvmpipe|softpipe|swiftshader|lavapipe|swrast",
              "H": {"gles": "^(?!.*Panfrost)Mali-G57", "vulkan": "^Wrapper\\(Mali-G57"},
              "K": {"gles": "^Mali-G57.*\\(Panfrost\\)", "vulkan": "^(?!Wrapper)Mali-G57"},
              "X": {"gles": ".", "vulkan": "."}},
 "preflight": {"battery_min_percent": 80, "must_be_absent": ["/run/t70pro/perf-max"],
               "must_not_match": [{"argv": ["waydroid", "status"], "pattern": "Session:\\s*RUNNING", "message": "the Waydroid session is running"}]},
 "pin_methods": {"H": {"pin": ["fix", "ged"], "top": ["ged_floor", "fix"]}, "K": {"pin": ["devfreq"], "top": ["devfreq_floor"]}},
 "wsi_env": {"shipped": {}, "equal": {"MESA_VK_WSI_DEBUG": "sw,linear"}},
 "conditions": {
  "A":    {"title": "as shipped", "gpu": {"mode": "as_is"}, "cpu_floor": false, "dram_floor": false, "k_profiling": 1, "h_job_trace": 1},
  "AT":   {"title": "H held at its top frequency", "gpu": {"mode": "top"}, "cpu_floor": false, "dram_floor": false, "k_profiling": 1, "h_job_trace": 1},
  "B":    {"title": "equal clock 921 MHz", "gpu": {"mode": "pin", "mhz": 921}, "cpu_floor": true, "dram_floor": true, "k_profiling": 1, "h_job_trace": 1},
  "BN":   {"title": "equal clock 921 MHz, GPU instruments off", "gpu": {"mode": "pin", "mhz": 921}, "cpu_floor": true, "dram_floor": true, "k_profiling": 0, "h_job_trace": 0},
  "S700": {"title": "clock sweep 700 MHz", "gpu": {"mode": "pin", "mhz": 700}, "cpu_floor": true, "dram_floor": true, "k_profiling": 1, "h_job_trace": 1},
  "S390": {"title": "clock sweep 390 MHz", "gpu": {"mode": "pin", "mhz": 390}, "cpu_floor": true, "dram_floor": true, "k_profiling": 1, "h_job_trace": 1}},
 "workloads": {
  "gl-2240":      {"kind": "glmark2", "binary": "glmark2-es2-wayland", "size": "2240x1400", "scenes": "glmark2-subset",  "duration_s": 5.0, "preroll": "shading:shading=phong", "preroll_s": 3.0, "offscreen": true, "context": "session", "timeout_s": 300, "judged": true,  "est_s": 85},
  "gl-2240-full": {"kind": "glmark2", "binary": "glmark2-es2-wayland", "size": "2240x1400", "scenes": "glmark2-default", "duration_s": 5.0, "preroll": "shading:shading=phong", "preroll_s": 3.0, "offscreen": true, "context": "session", "timeout_s": 600, "judged": true,  "est_s": 220},
  "gl-800":       {"kind": "glmark2", "binary": "glmark2-es2-wayland", "size": "800x600",   "scenes": "glmark2-subset",  "duration_s": 5.0, "preroll": "shading:shading=phong", "preroll_s": 3.0, "offscreen": true, "context": "session", "timeout_s": 300, "judged": false, "est_s": 85},
  "gl-sweep":     {"kind": "glmark2", "binary": "glmark2-es2-wayland", "size": "2240x1400", "scenes": "glmark2-sweep",   "duration_s": 5.0, "preroll": "shading:shading=phong", "preroll_s": 3.0, "offscreen": true, "context": "session", "timeout_s": 120, "judged": false, "est_s": 20},
  "vk-2240-shipped": {"kind": "vkmark", "binary": "vkmark", "winsys": "headless", "size": "2240x1400", "scenes": "vkmark-default", "duration_s": 5.0, "preroll": "shading:shading=phong", "preroll_s": 3.0, "present": "mailbox", "pixel_format": "B8G8R8A8_SRGB", "wsi": "shipped", "offscreen": true, "context": "session", "timeout_s": 300, "judged": false, "est_s": 85},
  "vk-2240-equal":   {"…same…": "", "wsi": "equal", "judged": true},
  "vk-800-shipped":  {"…same…": "", "size": "800x600", "wsi": "shipped", "judged": false},
  "vk-800-equal":    {"…same…": "", "size": "800x600", "wsi": "equal", "judged": false},
  "vk-sweep":        {"…same…": "", "scenes": "vkmark-sweep", "wsi": "equal", "judged": false, "timeout_s": 120, "est_s": 20}},
 "order": ["H1", "K1", "H2"],
 "boots": {
  "H1": {"mode": "H", "blocks": [
    {"condition": "A",  "items": [["gl-2240", 5], ["gl-2240-full", 5], ["vk-2240-shipped", 5], ["vk-2240-equal", 5], ["gl-800", 3], ["vk-800-shipped", 3], ["vk-800-equal", 3]]},
    {"condition": "AT", "items": [["gl-2240", 5], ["vk-2240-equal", 5], ["gl-800", 3]]},
    {"condition": "B",  "items": [["gl-2240", 5], ["vk-2240-equal", 5], ["gl-800", 3], ["gl-sweep", 1], ["vk-sweep", 1]]},
    {"condition": "BN", "items": [["gl-800", 3]]},
    {"condition": "S700", "items": [["gl-sweep", 1], ["vk-sweep", 1]]},
    {"condition": "S390", "items": [["gl-sweep", 1], ["vk-sweep", 1]]}]},
  "K1": {"mode": "K", "blocks": [
    {"condition": "A",  "items": "the same as H1 block A"},
    {"condition": "B",  "items": "the same as H1 block B"},
    {"condition": "BN", "items": [["gl-800", 3], ["vk-2240-equal", 3]]},
    {"condition": "S700", "items": [["gl-sweep", 1], ["vk-sweep", 1]]},
    {"condition": "S390", "items": [["gl-sweep", 1], ["vk-sweep", 1]]}]},
  "H2": {"mode": "H", "blocks": [
    {"condition": "B", "items": [["gl-2240", 3], ["vk-2240-equal", 3]]},
    {"condition": "A", "items": [["gl-2240", 3], ["gl-2240-full", 3], ["vk-2240-equal", 3]]}]},
  "KT": {"mode": "K", "session": "headless", "blocks": [
    {"condition": "A", "items": [["kmscube", 1], ["gl-drm-offscreen", 1], ["gl-drm", 1], ["vk-kms", 1], ["vkcube", 1]]}]}},
 "comparisons": [
  {"name": "as-shipped",     "kind": "cross", "role": "verdict", "h": ["H1", "A"],  "k": ["K1", "A"],
   "bracket": {"first": ["H1", "A"], "second": ["H2", "A"]}},
  {"name": "as-shipped-top", "kind": "cross", "role": "verdict", "h": ["H1", "AT"], "k": ["K1", "A"],
   "bracket": {"first": ["H1", "B"], "second": ["H2", "B"]}},
  {"name": "equal-clock",    "kind": "cross", "role": "beside",  "h": ["H1", "B"],  "k": ["K1", "B"],
   "bracket": {"first": ["H1", "B"], "second": ["H2", "B"]}},
  {"name": "wsi-effect-h",   "kind": "within", "a": ["H1", "A", "vk-2240-equal"], "b": ["H1", "A", "vk-2240-shipped"]},
  {"name": "wsi-effect-k",   "kind": "within", "a": ["K1", "A", "vk-2240-equal"], "b": ["K1", "A", "vk-2240-shipped"]},
  {"name": "wsi-size-h",     "kind": "within", "a": ["H1", "A", "vk-800-equal"],  "b": ["H1", "A", "vk-800-shipped"]},
  {"name": "k-profiling-gl", "kind": "within", "a": ["K1", "B", "gl-800"],        "b": ["K1", "BN", "gl-800"]},
  {"name": "k-profiling-vk", "kind": "within", "a": ["K1", "B", "vk-2240-equal"], "b": ["K1", "BN", "vk-2240-equal"]},
  {"name": "h-job-trace-gl", "kind": "within", "a": ["H1", "B", "gl-800"],        "b": ["H1", "BN", "gl-800"]}]
}
```

The real file spells out every workload and block in full (JSON has no "the same as"). Trend workloads in the same table: `kmscube` (`{"kind": "kmscube", "frames": 600, "context": "system"}`), `gl-drm-offscreen` (glmark2, binary `glmark2-es2-drm`, off-screen, 2240x1400, subset), `gl-drm` (the same on the panel: `"offscreen": false`, no size), `vk-kms` (vkmark, `"winsys": "kms"`, default list, `wsi` `shipped`), `vkcube` (`{"kind": "vkcube", "frames": 300, "context": "system"}`); all `"judged": false`, `"context": "system"`. The clock sweep is read from the within pairs the report builds itself from conditions S390, S700 and B.

`plan.py` validates: every name used exists; `mode` of a boot is H or K; a condition's `gpu.mode` is one of `as_is`, `top`, `pin`; `k_profiling` and `h_job_trace` are 0 or 1; repetitions ≥ 1; a `bracket` names two (boot, condition) pairs of H boots; a key `input_injection` set to true is refused ("not available").

### 7.2 Order within a boot

1. `state.restore_all()` and leftover kit units stopped; display-on hold and the 5 s wait for the backlight (4.4); preflight; `000-inventory`.
2. First boot of a round: ROUND `start-temps`. Later boots: `wait_for_start_temps()` of the first boot's values (`gpu2` and battery within `gates.cross_boot_temp_c`, up to `gates.cross_boot_wait_max_s`; not reached: flag in ROUND, printed by compare under "conditions that differed").
3. Per block: `prepare(condition)`; one warm-up per distinct (kind, binary, scenes) of the block, with the first item that has it, results never counted; then pass 1 = repetition 1 of every item in the order given, pass 2 = repetition 2 of every item that has one, and so on (round-robin, so the spread of a workload's values contains the drift of the session); `release()`.
4. ROUND `boot-done`; display hold ended; everything restored; a line with the size of the round directory.

Estimate with the default plan (program time from `est_s`, plus 30 s per step for the gate, warm-ups included): H1 about 2 h 35 min, K1 about 2 h 10 min, H2 about 50 min. `t70pro-gpu-bench plan` prints it per block.

### 7.3 What runs where

| | H1 | K1 | H2 |
|---|---|---|---|
| A as shipped | glmark2 2240 (subset ×5, default list ×5), vkmark 2240 (shipped ×5, equal ×5), 800x600 of each ×3 | the same | glmark2 subset ×3, default list ×3, vkmark equal ×3 |
| AT H at its top | glmark2 subset ×5, vkmark equal ×5, glmark2 800 ×3 | not run: K as shipped already holds its limit | - |
| B equal clock 921 MHz | glmark2 subset ×5, vkmark equal ×5, glmark2 800 ×3, sweep pair | the same | glmark2 subset ×3, vkmark equal ×3 |
| BN instruments off | glmark2 800 ×3 without the job trace | glmark2 800 ×3, vkmark equal ×3 without profiling | - |
| S700, S390 | sweep pair | sweep pair | - |

The bracket's repetition counts in H2 equal `stats.min_valid`, so every judged workload gets a boot term; a repetition that stays void after `attempts_max` attempts leaves that workload's lines provisional rather than adding runs.

### 7.4 What is void

The table of 5.10, plus from the parsers `software_renderer` and `unexpected_renderer`, plus from the launcher `uclamp_not_applied`. A void result stays in the record with its rules and never enters a bound. The repetition is tried again at once, up to `attempts_max` attempts. At compare time, besides: `shell_unverified` (indirect shell readings only, when `stats.indirect_shell_ok` is false) and whole lines VOID for "not comparable", "format not as named" and too few valid results (6.5).

### 7.5 Inventory (runner)

Into `000-inventory/`, each as its own file, then `result.json` with a summary: stack, session, chip; `/proc/version`; `/etc/os-release`; `dpkg-query -W` of `mesa-libgallium libegl-mesa0 libhybris hybris-vulkan mesa-vulkan-panvk-v9 qtmir-qt5-mir2 lomiri lomiri-system-compositor glmark2-es2-wayland vkmark repowerd`; the session manager's environment (`systemctl --user show-environment`, redacted); in session context `eglinfo -B`, `vulkaninfo --summary`, `wayland-info` (when installed), and every `workloads.inventory_commands()`; `conditions.describe()`; `/proc/meminfo`; the environment variables `QSG_*`, `QT_*`, `MIR_*` of the `lomiri` process; on H whether `/var/lib/lomiri-system-compositor/hwc2-device-composition` exists, the command line of `Xwayland`, whether tracefs and `events/mali/mali_job_slots_event` exist, and the module parameters `/sys/module/ged/parameters/gpu_opp_logs_enable` (when present); on K `ls -l` of `/dev/dri`, the panfrost lines of `/proc/interrupts`; the plan and its checksum. Never: `/proc/cmdline`, bootconfig, serial numbers, addresses of network interfaces, anything of the modem.

### 7.6 Mode K trend (runner)

`t70pro-gpu-bench trend` runs plan boot `KT` (stack K, session `headless`: the programs need the display for themselves) in the round named `trend`, one boot directory per run, with the same records, sampler and void rules. Environment of the system context: `XDG_RUNTIME_DIR=run_dir()/xdg` (0700), `GBM_BACKEND=dri`, `__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json`, the lines of `/usr/libexec/t70pro/kms-vulkan env`, `PATH`; nothing of libhybris. The KMS card is the DRM card whose driver is not panfrost. `kmscube -D <card> -c <frames>` (parser: `Rendered <n> frames in <s> sec (<fps> fps)`); `vkcube --wsi display --c <frames>` (value: frames over wall time; the display's refresh bounds it, which the record states as `"vsync": true`). Trend results are never paired across stacks; `status` lists them.

---

## 8. The thirteen measurement-validity problems

| # | Problem | In this kit |
|---|---|---|
| 1 blocker | vkmark headless: the H side carries the wrapper's presentation path | Two variants of every vkmark item. `shipped` is recorded as such and never judged. `equal` (`MESA_VK_WSI_DEBUG=sw,linear` on both stacks) is judged only when H shows that the variable acts (within comparison `wsi-effect-h`); the report prints the variant on every line and never forms a ratio across variants. A Vulkan program without WSI: phase 2. |
| 2 blocker | glmark2 off-screen leaves the shell drawing | Void rule `shell_drawing` on every off-screen step of both stacks (5.10). K: growth of the shell's `drm-engine-fragment` (exact, profiling on). H: job starts of `lomiri` and `lomiri-system-compositor` from kbase's `mali:mali_job_slots_event` in a private tracefs instance (exact as to whether the shell submitted GPU work; the event is in the built module, its presence on the tablet is a device item). Both stacks also record the shell's CPU share and the panel's frame-buffer changes; when no exact reading exists, owner decision 6 says whether the indirect ones admit a result. Other GPU clients are voided by `gpu_background`. `T/vm-check.sh` answers in the Lomiri VM whether the shell draws during the run. If it does, glmark2 is void throughout and carries no GLES verdict here; the window-system-free programs are phase 2. |
| 3 | One boot per mode, H first | The round is H1, K1, H2, with H2 repeating every judged workload 3 times in the bracket condition of each comparison (A for "as shipped", B for "at its top" and "equal clock"). The measured difference of the two H boots enters the standard error; above 1 % the result is UNDECIDED; without H2 every verdict is marked provisional. Repetition counts are fixed in the plan; no second look. |
| 4 | Pass A measures the blob's governor | An untimed first scene in the same process; time at each frequency recorded per step and `share_at_top` printed beside every as-shipped line; condition AT (H floor at its top); the as-shipped result needs both comparisons. |
| 5 | Equal clock checked from requested values | H pins with `fix_target_opp_index` first (it sets `DVFS_FIX_OPP`, under which gpufreq skips every other commit), the GED limits as fallback; void below 99 % of the time at the pinned point (differences of `opp_logs` / `trans_stat`, which record the driver's committed point) and void when `DVFSState` lost bit `0x4` by the end of a `fix` step; a measured clock per step (H `FmeterFreq` from the clock meter during the untimed scene, with `Con1Freq` from the PLL register beside it; K cycles over engine time), void beyond 1 %; core mask sampled every second on H; `is_gpu_limit` not used on K (cooling state and `max_freq` instead); a three-point clock sweep per stack with glmark2 and vkmark scenes. The sweep with our own fill test: phase 2. |
| 6 | W6 cannot decide at its thresholds | Phase 2 (Lomiri frames). Nothing on screen is judged here. |
| 7 | W5/W6 measured at different points | Phase 2. The sampler's `panel_fb` reading is the only thing here that both stacks share at the panel; it is recorded, not judged. |
| 8 | Headroom judged at a smaller size | Phase 2. No headroom rule exists in this compare tool. |
| 9 | Warm caches and background load | A warm-up per program and list in every block of every boot; preflight and gate "no unit restarted in the last 60 s" with the unit named; idle gate "total below 5 %, each big core 95 % idle, over 15 s"; a gate that does not open means the step is not run; per step the CPU share of everything else (the kit's own time left out), void above the threshold, the same on both stacks; per step the GPU work of every other client (K engine time, H job starts), void above its threshold; unit restarts read at the gate, at the start, every 10 s and at the end of every step, void when any happened. The discarded on-screen pass: phase 2. |
| 10 | Whole-number fps against 2 % | glmark2: the frame time (0.001 ms), never FPS or score; vkmark: n as [n, n + 1); bounds from the worst ends of the intervals. |
| 11 | Render target chosen per driver | glmark2 with a fixed `--visual-config`; vkmark with a named `--pixel-format` and `-p`; `Surface Config`, `Surface Size`, format and present mode compared, no ratio when they differ; `-d` only in an untimed probe that names the same format and present mode, whose `Selected swapchain format` must equal the named one (vkmark falls back silently on a name it does not know); suite means over scenes valid on both sides; a scene that runs in H and not in K is a FAIL of its own. |
| 12 | Environment allow-list; instruments in the timed path | Programs start inside the session user's manager and get its whole environment; the inventory saves that environment and every step saves the program's real one; the GPU instruments are condition settings whose cost is measured and printed: panfrost profiling in K (B against BN, glmark2 800x600 and vkmark), the job trace in H (B against BN, glmark2 800x600, the CPU-bound case where a per-job cost would show first). |
| 13 | Records and tools | The run is a transient unit started with `--collect`; every step start is marked in the kernel log; pstore is copied first thing after an unclean end; H keeps the whole kernel log with a 5 s sync; `min_freq` on K is released through `gpu-floor`; no announcement on a terminal and no input injection exist. |
| work list, last | `strace` and `wayland-utils` missing from the image | Added to `extra_packages` in `host/build-rootfs.sh`; the inventory uses `wayland-info` when it is there. |

---

## 9. Extension points for phase 2 (names only; no code behind them)

- `workloads.register(kind, workload)`: further kinds (`fbo-bench`, `qsg-bench`, a WSI-free Vulkan program, the WebGL page, Lomiri's frames) with plan entries of their own.
- `Command.offscreen = False` with `Conditions.begin(panel_probe=False)`: on-screen steps (no `shell_drawing` rule, no debugfs read in the timed part).
- `Command.context`: a third value for programs started as an app of the shell.
- `compare`: comparison key `"rule"`; only `"throughput"` (the default) exists. Any other value gives VOID "no such rule".
- Evidence key `shell.frames` (always null in this kit; `judge()` ignores a null): the frames Lomiri reports for the counted window once qtmir records its own frame statistics, which would give both stacks the same exact shell reading.
- Plan key `input_injection`: refused when true.

---

## 10. Owner decisions, with the default in force until told otherwise

1. Margin 0.98, one-sided 95 %, 5 repetitions (3 for the 800x600 items), scene floor 0.95, bracket tolerance 1 %. With 3 repetitions per side in the bracket and a run-to-run spread of 1 %, the two H boots' point estimates differ by more than 1 % in roughly one bracket in six from noise alone, which gives UNDECIDED, never a false PASS. Alternatives: a wider tolerance, or more H2 repetitions (about 4 min per repetition of a 2240 item).
2. The second H boot is part of the round (about 50 min). Without it every verdict is printed as provisional.
3. Input injection: none. No code path for it exists; the plan key `input_injection` is refused.
4. K runs with panfrost profiling on in every judged condition (it gives the exact shell reading and the measured clock; it costs K a little, and that cost is measured and printed). Alternative: off, with the indirect shell reading on K too.
5. The as-shipped result needs K to pass against H held at its top as well (`require_h_top`).
6. Shell readings. H uses the kbase job trace when the tablet has the event (exact); K uses profiling (exact). When a step has only the indirect readings (no tracefs or no event on H, or profiling off on K), the default admits it when both indirect readings are quiet and marks the line "shell idleness: indirect" (`stats.indirect_shell_ok` true). Alternative: such results never enter a verdict.
7. vkmark `equal` without a visible effect on H: UNDECIDED. Alternative: trust it (`vk_equal_trust`).
8. Void thresholds of 5.10 and gate values of 5.7 as listed in the plan, including 4 shell job starts per second on H against a 0.5 % shell GPU share on K (both about two shell frames per second).
9. A condition with a CPU floor is skipped in a boot whose thermal guard does not hold.
10. K is measured with the limit the tablet has stored (921 MHz unless `gpu-max` says otherwise); the kit never raises it.
11. Time: about 2 h 35 min, 2 h 10 min and 50 min for the three boots. `--skip gl-2240-full` saves about 25 min per full boot; `--skip vk-800-shipped,vk-800-equal` about 10.
12. glmark2 that is void throughout because the shell draws: it is still run and recorded (kept as a mode trend), not skipped.
13. The H job trace is an instrument in the as-shipped condition of H (one filtered tracepoint per GPU job). Default: on, its cost printed from H1 B against BN. Alternative: off in A and AT, which leaves H's as-shipped results with indirect shell readings only.
14. If the VM check shows that the shell draws while glmark2 runs off-screen, phase 1 has no GLES verdict. One more option exists that this kit does not implement: switch the panel off through the shell's own screen service for off-screen steps (Mir then stops compositing) while a "keep the system active" request keeps the tablet awake. It changes the conditions of both stacks and needs the owner's word before anyone writes it.

---

## 11. Tests

### 11.1 Fake root (conditions: `T/fakeroot.py`)

`python3 -B T/fakeroot.py make DIR --stack H|K [--chip MT6789|MT6789T] [--session lomiri|headless] [--gpufreq legacy|v2] [--no-tracefs]` builds every file of section 5 in the kernel's own format (tables with the real frequencies of both chip grades; H status and fix files in the `v2_legacy` spelling unless `--gpufreq v2`), plus: on H a tracefs at `/sys/kernel/tracing` with `instances/` and `events/mali/mali_job_slots_event/` (left out with `--no-tracefs`), `/proc/stat`, `/proc/meminfo`, `/proc/version`, `/proc/sys/kernel/random/boot_id`, `/proc/<pid>/{comm,stat,status,environ}` for `lomiri` (pid 2001, uid of the caller), `lomiri-system-compositor` (pid 1501, H only), `thermal_core` (pid 801); thermal zones `soc_max`, `cpu_little1..4`, `cpu_big1..4`, `gpu1`, `gpu2`, `soc1`, `soc2`; cooling devices for CPU and GPU; a battery at 90 %, `Charging`; a backlight; `/sys/kernel/debug/dri/0/state`; `/dev/kmsg` as a regular file; `/usr/libexec/t70pro/gpu-floor` (writes the table top to `min_freq`); `/etc/os-release`; `/run/user/<uid>/`; `fake/scenario.json` with defaults.

As a module: `make(dir, stack, chip="MT6789", session="lomiri") -> None`, `class FakeKernel(dir)` with `step(dt)` and `start()`/`stop()` (a thread stepping every 10 ms), and `python3 -B T/fakeroot.py serve DIR` doing the same as a process.

### 11.2 What the emulator does (MUST)

- Turns a write into the file's read format: `fix_target_opp_index` (`6` → `[GPUFREQ-DEBUG] fix OPP index: 6`, `-1` → `[GPUFREQ-DEBUG] fixed OPP index is disabled`; with `--gpufreq v2` the `v2` lines), and with it `[GPU-OPP] Index`/`Freq` and `[Common-Status] DVFSState` bit `0x4` in `gpufreq_status`; the two GED files (index, then a text line), `min_freq`/`max_freq` (effective range: lowest never above highest), `scaling_min_freq`, `set_freq`, `profiling`.
- Moves the current frequency to what the pins allow; while `fake/gpu-busy` names a pid it adds time at that frequency to `opp_logs` / `trans_stat`, creates and advances `/proc/<pid>/{comm,stat,fdinfo/5}` (engine time and cycles at the current frequency, only while profiling reads 1), and advances `/proc/stat`. `FmeterFreq` and `Con1Freq` read the current frequency while `fake/gpu-busy` names a pid, 0 otherwise.
- tracefs (H): a directory made under `instances/` gets `trace`, `trace_clock` (reads `[local] global counter uptime perf mono …` with the chosen one in brackets), `events/mali/mali_job_slots_event/{enable,filter}`. While `enable` reads 1 it appends job-start lines in the real format (`<comm>-<pid> [000] ..... <mono seconds>: mali_job_slots_event: gpu=0 event=16777216 tgid=<t> pid=<t> job_id=<n>`) for every busy process whose tgid passes the filter (the emulator evaluates the two filter forms the kit writes: `tgid != A && tgid != 0`, and an empty filter), at 100 jobs per second for the workload and, while the scenario says so, for the shell and for `others`. An empty write to `trace` empties it.
- Follows `fake/scenario.json`, times in seconds since the emulator started:

| key | effect |
|---|---|
| `shell_draws` (bool) | while a workload is busy the shell's CPU time, its `drm-engine-fragment` (K, profiling on), its job-start lines (H, trace enabled) and the `fb=` ids advance |
| `others_draw` (bool) | the same for a process `maliit-server` (pid 2101) that is neither shell nor workload |
| `trace_lost` (bool) | the instance's `trace` gets a `CPU:0 [LOST 12 EVENTS]` line |
| `dvfs_drop_at_s` | from then on `DVFSState` reads without bit `0x4` while `fix_target_opp_index` still names the index |
| `fmeter_zero` (bool) | `FmeterFreq` reads 0 |
| `thermal_at_s` | from then on the GPU cooling state is 1; H: `is_gpu_limit` 1; K: `max_freq` one point lower |
| `unpin_at_s` | from then on the current frequency ignores the pin |
| `unit_restart_at_s`, `unit` | `NRestarts` of that unit in `fake/units.txt` grows by one |
| `kmsg_at_s`, `kmsg_line` | appends the line to `/dev/kmsg` in record format |
| `opp_logs` = `unsupported` | `opp_logs` / `trans_stat` read `Not Supported.` |
| `debugfs_state` = false | no `state` file |
| `busy_other` (0..1) | adds that share of CPU time to `/proc/stat` |

`fake/units.txt`: lines `<scope> <unit> <NRestarts> <ActiveEnterTimestampMonotonic µs>`, scope `system` or `user`.

### 11.3 Fake programs (MUST)

Runner's:
- `systemd-run`: drops its options; with `--unit=NAME` writes its own pid to `$T70_BENCH_ROOT/fake/unit-pids/NAME` (adding `.service` when missing), applies `--setenv`, then `exec`s the command, so the pid stays.
- `systemctl`: `--user show -p MainPID --value UNIT` prints that pid (0 when unknown); `--user show-environment` prints `fake/session-env` (default: a handful of variables including `WAYLAND_DISPLAY`); `show '*.service' -p …` (with or without `--user`) prints one block per line of `fake/units.txt` of that scope, blocks separated by an empty line, `Key=Value` lines; `stop`, `kill`, `reset-failed`, `is-active` succeed and append their arguments to `fake/systemctl.log`.
- `uclampset`: `-m N -p PID` writes N to `fake/uclamp/PID`; `-p PID` alone prints a line containing `min: N`.
- `repowerd-cli display on`: sleeps until terminated. `waydroid status`: prints `Session:\tSTOPPED`. `getprop`: prints `running` for `init.svc.thermal_core`. `dpkg-query`, `eglinfo`, `vulkaninfo`, `wayland-info`: print a few plausible lines. `kmscube`: prints `Rendered 600 frames in 10.000 sec (60.000 fps)`. `vkcube`: sleeps 0.2 s.

Steps':
- `glmark2-es2-wayland`, `glmark2-es2-drm`, `vkmark`: parse the real options of 6.1 / 6.2; print the header and one scene line per benchmark in the exact upstream format, with the flush behaviour of the real programs (the `[scene] options:` part written and flushed at the scene's start, the rest of the line at its end); each scene takes `scene_time_s` of wall time; write their pid to `fake/gpu-busy` for as long as scenes run and remove it at exit.
- They read from `fake/scenario.json`: `renderer` (`{"gles": …, "gles_vendor": …, "vulkan": …}`, default by stack: H `Mali-G57 MC2` / `Wrapper(Mali-G57 MC2)`, K `Mali-G57 MC2 (Panfrost)` / `Mali-G57 MC2`), `fps` (`{"glmark2": 300.0, "vkmark": 250}`), `fps_follows_clock` (bool: scale by current over top frequency of the fake root), `noise` (relative, with `seed`), `scene_time_s` (default 0.2), `hang` (program name: sleep forever after the header), `fail` (program name: exit 1 after the header), `unsupported_scene` (a scene key reported as unsupported), `wsi_gain` (factor applied to vkmark when `MESA_VK_WSI_DEBUG` contains `linear`), `vk_formats` (list printed by the `-d` probe, default `B8G8R8A8Unorm R8G8B8A8Unorm B8G8R8A8Srgb R8G8B8A8Srgb`).
- `vkmark -d` prints `Debug: SwapchainWindowSystem: Available surface format <F>` per entry of `vk_formats` and `Debug: SwapchainWindowSystem: Selected swapchain format <F>`: the named format when its normalised name is in `vk_formats`, else the first entry (the real program's silent fall-back).

### 11.4 What each owner's tests cover

- conditions: both stacks, both chip grades (38 and 45 points on H; 12 and 14 on K); both gpufreq spellings on H; every pin method and its release; the job trace (instance made, filter per step, counts per process, lost events, instance removed after every way of ending, no tracefs → `active` false and the warning); restore after a normal end, after an exception, after `SIGINT` and `SIGTERM`, and by `restore_all()` in a new process after `SIGKILL`; a state file of another boot id; each row of the void table through a scenario; gates (idle not reached, unit restarting, heat wait); `opp_logs` unsupported; sampler header and row count; the kernel-log follower on a regular file.
- steps: both parsers on the samples (complete, cut off, unsupported scene, failed, software renderer, wrong stack's renderer); list files load; command lines exactly as 6.1 / 6.2; statistics against numbers worked out by hand in the test (equal values, one decimal of difference, n = 3 and n = 5, the t table lookups); compare on made-up rounds: level → PASS, K 3 % behind → FAIL, K 5 % ahead → PASS, noisy → UNDECIDED, a void repetition left out, a scene missing in K → FAIL, sizes differ → VOID, shipped never judged, equal without effect → UNDECIDED, no second H boot → provisional, the two H boots 2 % apart → UNDECIDED, a bracket with only 2 valid values → provisional, probe format not as named → VOID, an indirect-only result with `indirect_shell_ok` false → excluded as `shell_unverified`, `--rejudge` with another threshold.
- runner: durable writes (a refused overwrite, a torn last JSON line); plan validation, `--skip`, expansion order (round-robin) and estimate; launcher on the fakes (gate, uclamp read-back, marks, time limit on `hang`); a whole round H1 → K1 → H2 on fake roots with `plan-test.json` ending in a `REPORT.txt`; killing the runner at every PROGRESS line of one boot and resuming to the same set of results; a hanging program cut at its limit and given up after `attempts_max`; exit codes 3, 4, 5, 6; after every ending the fake root's settings equal their starting values.

Each owner's own tests pass without the other owners' files (substitute them with `unittest.mock`); the end-to-end test needs all three.

### 11.5 `T/run-tests.sh`

`cd` to the tree; `PYTHONDONTWRITEBYTECODE=1`; `T70_BENCH_LIB=overlay/system/usr/lib/t70pro/gpu-bench`, `T70_BENCH_SHARE=overlay/system/usr/share/t70pro/gpu-bench`; `PATH=tests/gpu-bench/fakebin:$PATH`; then: `python3 -B -m unittest discover -s tests/gpu-bench -p 'test_*.py' -v`; a syntax check of every Python file with `ast.parse` and of every shell file with `sh -n`; `D/plan.json` and `T/plan-*.json` load and validate; a grep over the package (`G/`, not the entry point, whose manual names the owner's own commands between the boots) that fails on any of `reboot`, `poweroff`, `lxc-`, `uinput`, `panfrost-once`, `mmcli`, `ofono`, `gadget` (the allow-list of rule 0.5) and on `open(` or `os.open(` given a literal that starts with `/sys`, `/proc`, `/etc`, `/run`, `/dev` or `/var`; a grep over all of the kit's files that fails on a date (`\b20[0-9][0-9]-[0-9][0-9]\b`), on `TODO`, `FIXME`, `phase 1`, `phase 2`, `PLAN.md`, `REVIEWS`. Exit status 1 on any failure. On the builder: `orb -m builder -u builder bash -c 'cd ~/src/wt/port-gpu-bench && sh tests/gpu-bench/run-tests.sh'`.

### 11.6 `T/vm-check.sh` (written and checked with `sh -n` here; run later in the Lomiri VM)

Inside a session of the VM, with `T70_BENCH_STACK=X` and `plan-vm.json` (one block, condition A, `gl-2240` and `vk-2240-shipped` with 2 s scenes, tiny gates): runs the real programs through the kit and prints (1) whether both parsers read the real output and every scene of the lists is known to the programs (one run of each default list with 0.2 s scenes), (2) the shell's CPU share during 20 s of rest and during the glmark2 run, and the verdict of the `shell_drawing` rule: the answer to "does the shell draw while glmark2 runs off-screen" (in the VM the shell renders with llvmpipe, so its drawing shows directly as CPU time), (3) the vkmark probe's available and selected formats for both WSI variants, (4) whether `/sys/kernel/debug/dri/*/state` exists there and how many `fb=` changes the 1 Hz reading saw at rest and during the run.
