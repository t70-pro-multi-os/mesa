# perf-parity / kernel: why Mesa (mode K) can be slower than the blob (mode H) on the kernel side, and what closes each gap

2026-12-02. Read-only work from source and earlier documents. Nothing here was run on the tablet; every number that is not a constant read in code is an estimate and says so. Marks: **[source]** read in code (file:line), **[doc]** from an earlier document, **[guess]** inference or estimate.

Paths used below
- `PF` = builder `~/ubuntu-touch-t70pro/kleaf/kernel-6.12/drivers/gpu/drm/panfrost` (HEAD has the eight clock-scaling commits, last `b7b1272ae`; uAPI is still 1.2, `PF/panfrost_drv.c:599-600`)
- `SCHED` = builder `~/ubuntu-touch-t70pro/kleaf/kernel-6.12/drivers/gpu/drm/scheduler`
- `KB` = builder `~/ubuntu-touch-t70pro/kleaf/vendor/mediatek/kernel_modules/gpu/gpu_mali/mali_avalon/a16w_jm/drivers/gpu/arm/midgard` (kbase r54p0, `KB/Kbuild-mtk-custom-env:8`; module `mali_kbase_mt6789_a16w_jm.ko`)
- `KDM` = builder `~/ubuntu-touch-t70pro/kleaf/kernel_device_modules-6.12`
- `GED` = `KDM/drivers/gpu/mediatek/ged`, `GF` = `KDM/drivers/gpu/mediatek/gpufreq/v2`
- `MESA` = builder `~/src/wt/mesa-feat/base` (`f68fa3c`)
- `PORT` = builder `~/ubuntu-touch-t70pro` (branch `halium-16.0`, `0b0199d`)

---

## 0. Short answer

Ranked for **UI smoothness** (frame deadline misses):

1. **K-01 Clock at the start of a burst.** After an idle gap panfrost is back at 390 MHz and the governor only looks again 32 ms after the GPU wakes; the top frequency arrives 32 to about 59 ms into a swipe, i.e. the first 2 to 4 frames run 2.36x slower than at 921 MHz. Fix: hold the top OPP while the display is on (or boost on wake / on touch).
2. **K-03 DRAM speed is not driven by the GPU in K.** The blob's kernel side tells the SSPM firmware what the GPU does (`mtk_gpu_qos`), which raises the DRAM step; that module is excluded in K. Size unknown, cheap to test, could be the largest item for full-screen fill at 2240x1400.
3. **K-04 / K-09 Job hand-off.** kbase completes a job and starts the dependent one inside the hard interrupt. panfrost needs an interrupt thread wake-up plus a normal-priority workqueue wake-up, both on whatever (little, slow) core takes them, with real-time threads' frequency boost switched off by the port. At least 2 hand-offs per frame.
4. **K-02 Top frequency.** Default cap 921 MHz, the blob's top on an MT6789 is 1003 MHz (1100 MHz on an MT6789T): 8.2 % less peak clock until `gpu-max full` is validated.
5. **K-06 Compositor priority.** All panfrost files are NORMAL priority (uAPI 1.2); a client's queued job runs before the compositor's. Same as the blob as used on Ubuntu Touch unless Mir asks for a priority there, but needed for "60 fps floor with headroom" under client load.

Ranked for **throughput benchmarks** (glmark2, vkmark, offscreen):

1. **K-02** top frequency (direct 8.2 %).
2. **K-05 + K-04** every job of a process waits for the previous one to finish (one shared tiler heap, implicit write fences), so vertex/tiler work of frame N+1 never overlaps fragment work of frame N, and each of the two hand-offs per frame costs a thread and a workqueue wake-up. At a few hundred frames per second that is a two-digit percentage [guess].
3. **K-03** DRAM step for fill-bound scenes.
4. **K-08** cache flush mode at the end of each job, **K-10** 4 KiB pages and uncached CPU mappings.

Where panfrost is already **equal or better** than the blob's kernel side: steady-state governor target (keeps load at 25 to 30 %, GED aims at about 70 %), idle power-off delay (50 ms against the blob's 10 ms), power-up sequence (supplies stay on), address-space handling per job (none), and CPU boosts (repowerd, touch boost and the power HAL are alive in both modes; FPSGO does nothing in either).

---

## 1. What the blob's kernel side does

### 1.1 OPP table and top frequency (gpufreq)

- 45 signed-off points, 1100 MHz down to 390 MHz, each with vgpu, vsram and the PLL post divider. Post divider /2 from 962 MHz up, /4 from 948 MHz down. [source] `GF/include/gpufreq_mt6789.h:280-326`
- Segment decides the top: MT6789 (or DT `max_gpufreq_support_off`) starts at index 7 = **1003 MHz**, 856.25 mV; MT6789T starts at index 0 = **1100 MHz**, 900 mV. So the working table has 38 points on an MT6789, 45 on an MT6789T. [source] `GF/gpufreq_mt6789.c:3203-3213`, `GF/include/gpufreq_mt6789.h:281-288`
- A frequency change: voltages through "springboard" points, then the hop (`__gpufreq_freq_scale_gpu`), or the reverse going down. [source] `GF/gpufreq_mt6789.c:727-864`
- The hop itself is MediaTek's frequency hopping driver, MFGPLL is `fh-id 6` of the MCUPM map; the call takes a spinlock with interrupts off and polls the firmware's answer for up to 10 ms. Both modes use it. [source] `KDM/drivers/clk/mediatek/clk-fhctl-mcupm.c:21,127-162`, `KDM/arch/arm64/boot/dts/mediatek/mt6789.dts` (fhctl node, `mfgpll { fh-id = <6>; }`)
- Voltages are lowered per chip by AVS fuses (`GPUFREQ_AVS_ENABLE 1`). Power only, not speed. [source] `GF/include/gpufreq_mt6789.h:143`

### 1.2 Power on and off (kbase + gpufreq)

- kbase calls the platform's `power_on_callback` / `power_off_callback`, which call `gpufreq_power_control(GPU_PWR_ON/OFF)` directly. No runtime-PM callbacks are installed unless the DT has `sleep-mode-enable = 1`; the MT6789 mali node does not have it. [source] `KB/platform/mt6789/mali_kbase_config_mt6789.c:107-241,512-523,533-543`, `KDM/arch/arm64/boot/dts/mediatek/mt6789.dts:3950` (node has only reg, interrupts, `operating-points-v2`, `#cooling-cells`, `ged-supply`)
- Power policy: coarse_demand (first in the list on real hardware). [source] `KB/backend/gpu/mali_kbase_pm_policy.c:38-50`
- Shader power-off hysteresis: 25 ticks of 400 us = **9.6 to 10 ms** ("set interval to 9600-10000us"). [source] `KB/platform/mt6789/Kbuild:35-36`, `KB/mali_kbase_config_defaults.h:110-118`, `KB/backend/gpu/mali_kbase_pm_driver.c:2566-2577,2598-2600`. After that the L2 goes off and the platform power-off runs [guess: chain not re-read line by line].
- Power on = both regulators enabled, then MFG0, MFG1, MFG2, MFG3 by hand (each: PWR_ON, poll, `udelay(100)`, release, SRAM poll), then clock mux and BG3D. Power off is the reverse **including the regulators**. [source] `GF/gpufreq_mt6789.c:618-721,1804-1860,1870-1935,2216-2354,2356-2396`
- Consequence [guess]: with a 60 Hz UI whose GPU work takes less than about 6 ms per frame the blob's GPU is powered off and on again **every frame**. MediaTek accepts that cost.

### 1.3 Clock policy (GED)

Three mechanisms in `GED/src/ged_dvfs.c`, all end in `ged_dvfs_gpu_freq_commit` -> gpufreq:

1. **Frame based** (`ged_dvfs_fb_gpu_dvfs`, `:2405`): from the measured GPU time of a frame against its target time; needs frame timestamps (queue/acquire/done) that Android's buffer queue sends through `/proc/ged`.
2. **Loading based** (`ged_dvfs_policy`, `:3016-3496`):
   - Load over a sliding window, default 8 ms. [source] `GED/include/ged_global.h:12`, `ged_dvfs.c:3364-3365,3392`
   - Bounds per OPP: up = `100 - margin`, down = up scaled by the next lower frequency; margin default 30 (dynamic 5..30 only with frame information). So **up at 70 % load, down at about 68 %**. `ultra_high = 95`, `ultra_low = 20`. [source] `ged_dvfs.c:311-338,455-479,3342-3350`
   - Steps: >= 95 %: 3 OPPs up; >= up bound: 1 OPP up; <= down bound: 1 OPP down; < 20 %: 1 OPP down (`DEFAULT_DVFS_STEP_MODE 0x103`). [source] `ged_dvfs.c:191,369-453,3395-3402`
   - Evaluated from a backup timer: **100 ms** by default (`lb_timeout`, `GED/src/ged_kpi.c:436-437`); when frame information exists it becomes the stride, 2 ms (`ged_kpi.c:1373-1394`, `ged_global.h:11`). [source] also `GED/src/ged_notify_sw_vsync.c:632-694`
   - "Fallback" when a frame is overdue: timer 1 ms, window 1 ms, no stepping down. Needs frame information. [source] `ged_global.h:15-17`, `ged_notify_sw_vsync.c:196-210`, `ged_dvfs.c:3241-3266,3404-3423`
3. **Input boost** to OPP 0 on a touch event sent from user space (`GED_DVFS_VSYNC_OFFSET_TOUCH_EVENT`): compiled in, but `boost_gpu_enable` is 0 by default, so **off**. [source] `ged_dvfs.c:96,1779-1784,3499-3524,4926`

What that means:
- Stock Android [guess from the constants]: from 390 MHz to the top (37 OPPs) in about 13 evaluations of 3 OPPs: about 13 ms in fallback, about 26 ms at the 2 ms stride, or one step by the frame-based formula.
- **Ubuntu Touch, mode H** [guess, to verify on device]: SurfaceFlinger does not run, so GED very likely gets no frame timestamps ([doc] `cpu-perf-plan.md:58` found the same for FPSGO). Then only the 100 ms loading-based timer is left: at most 3 OPPs per 100 ms, **more than a second from 390 MHz to the top**, and it aims at 70 % load. If that is what the tablet does, the blob baseline in H is itself clock-starved in bursts, and "at least equal to the blob" on clock policy is a low bar that panfrost already clears; the 60 fps floor is the harder requirement.

### 1.4 Job scheduling and interrupts (kbase)

- 3 job slots, 2 entries per slot in hardware. Defaults: scheduling tick 100 ms, soft stop after 1 tick (100 to 200 ms) when others wait, hard stop 50 ticks (5 s), reset 55 ticks (5.5 s), context time slice 50 ms. [source] `KB/mali_kbase_config_defaults.h:122-165,381`
- Atom priorities (4 levels); when a cross-slot dependency becomes runnable, lower-priority running atoms are soft-stopped (`kbase_job_slot_ctx_priority_check_locked`). [source] `KB/backend/gpu/mali_kbase_jm_rb.c:1414-1423`
- **Job interrupt is handled in the hard interrupt handler**: `kbase_job_irq_handler` takes `hwaccess_lock` and calls `kbase_job_done()` right there (`request_irq`, no thread). [source] `KB/backend/gpu/mali_kbase_irq_linux.c:60-102,240`
- **The dependent job is started from that same interrupt.** A fragment atom that depends on a vertex/tiler atom of another slot is already in the slot ring buffer, flagged `X_DEP_BLOCKED`; when the first completes, the flag is cleared in `kbase_js_complete_atom()` and `kbase_jm_try_kick()` / `kbase_backend_slot_update()` write it to the hardware, all under the interrupt. [source] `KB/mali_kbase_js.c:1403-1410,2887-2941`, `KB/backend/gpu/mali_kbase_jm_rb.c:1409-1432`, `KB/backend/gpu/mali_kbase_jm_hw.c:445-449`
- Completion events to user space go through a high-priority unbound workqueue (`mali_jd`, `WQ_HIGHPRI | WQ_UNBOUND`). [source] `KB/mali_kbase_jd.c:1511`
- Slot configuration per job [source] `KB/backend/gpu/mali_kbase_jm_hw.c:119-238`:
  - start flush: none if user space set `BASE_JD_REQ_SKIP_CACHE_START` and the previous atom on the slot was of the same context (else "invalidate shader, other" on this GPU, which has `FLUSH_INV_SHADER_OTHER`); otherwise clean+invalidate (`:151-168`)
  - end flush: none if `BASE_JD_REQ_SKIP_CACHE_END`; otherwise **clean only**, because this GPU has `CLEAN_ONLY_SAFE` (`:170-176`)
  - flush reduction with the flush id read at submit whenever the GPU is powered (`:147-149,194-195,701-713`, `KB/mali_kbase_jd.c:1041,1096`)
  - GPU id 0x9093 is product "tNAx" for kbase (arch major 9, product major 3): features `FLUSH_REDUCTION, CLEAN_ONLY_SAFE, FLUSH_INV_SHADER_OTHER, IDVS_GROUP_SIZE`. [source] `KB/mali_base_hwconfig_features.h:92-96`, `KB/include/uapi/gpu/arm/midgard/gpu/mali_kbase_gpu_id.h:166`
  - Whether the blob's user space actually sets the two SKIP flags is **not known**: the static analysis could not follow `core_req`. [doc] `blob/notes/job-construction.md:390`. The kbase job capture of boot A answers it.

### 1.5 Links from the GPU to the rest of the system

- **GPU -> DRAM**: `mtk_gpu_qos` gives the SSPM firmware a shared record `{ctx, frame, job, freq}` (`QOS_IPI_SETUP_GPU_INFO`); kbase fills it for every fragment atom that reaches the hardware, and `MTKGPUQoS_mode()` picks the prediction mode by GPU OPP band. The firmware's bandwidth predictor raises the DRAM step. [source] `KDM/drivers/gpu/mediatek/gpu_bm/gpu_bm.c:178-219,249-283,576-593`, `gpu_bm.h:31-37`, `KB/backend/gpu/mali_kbase_jm_rb.c:1388-1403`
- **GPU -> CPU**: none in the kernel. The listeners of GPU power changes are `fdvfs` (GPU EB, not on this chip) and `qpu_qos` (the DRAM one). [source] `GED/src/ged_eb.c:2245`, `gpu_bm.c:593`. GED feeds frame times to FPSGO, which boosts render threads; FPSGO gets no frames on Ubuntu Touch. [doc] `cpu-perf-plan.md:58`
- GED has a CPU idle latency request, debug only. [source] `ged_dvfs.c:111,2931-2936`

---

## 2. What panfrost does here

### 2.1 Clock scaling

- Governor simple_ondemand, MT6789 values: poll every **32 ms**, go to the maximum above **30 %** load, keep between 25 and 30 %, below 25 % take `load * f / 27.5 %`. [source] `PF/panfrost_mt6789.c:787-807`, `PF/panfrost_devfreq.c:346-353`, `kernel-6.12/drivers/devfreq/governor_simpleondemand.c:56-82`
- Timer is `DEVFREQ_TIMER_DELAYED` (fires also when CPUs idle). [source] `PF/panfrost_devfreq.c:200-205`
- Default cap **921 MHz** = the fastest OPP below 954 MHz, where MFGPLL's post divider changes; up to it a change is one hop and no post-divider write. `devfreq_max_mhz` (module parameter, writable at run time, a PM QoS max request) lifts it. [source] `PF/panfrost_mt6789.c:791-797`, `PF/panfrost_devfreq.c:20-82`; [doc] `k-panfrost-dvfs.md` sections 1 (item 7) and 4
- "full" needs: `t70pro-gpu-mode gpu-max full` (-> `devfreq_max_mhz=9999`), which adds 962 and 1003 MHz (1045 and 1100 MHz on an MT6789T). Those cross the /4 <-> /2 boundary; the code for it exists (`PF/panfrost_mt6789.c:388-411`) and passed the host model, but has never run on the tablet. A hop that does not arrive puts the GPU at the "safe point" (/16, at most 238 MHz) **until the next boot**. [source] `PF/panfrost_mt6789.c:298-324,413-422`; [doc] `k-panfrost-dvfs.md` sections 1 (items 2, 3, 6) and 3
- A change costs: two regulator reads, two regulator writes with `udelay` for the slew, the hop (section 1.1), register read-backs. It runs in devfreq's work, not in the job path. [source] `PF/panfrost_mt6789.c:119-205,371-483`
- The governor is suspended with the device (runtime suspend) and resumed with it; after a resume the first poll is one full interval later. [source] `PF/panfrost_device.c:453,473`, `PF/panfrost_devfreq.c:403-423`, `kernel-6.12/drivers/devfreq/devfreq.c:579-606`
- Thermal: devfreq cooling on zone gpu2 at 85 C, one OPP per step. A floor never beats the cap: `min` is clamped to `max`. [doc] `k-panfrost-dvfs.md` section 4; [source] `kernel-6.12/drivers/devfreq/devfreq.c:149-159`
- Nothing asks for DRAM bandwidth (no `interconnects`, no `opp-peak-kBps`). [doc] `k-panfrost-dvfs.md` section 6; [source] gpu node in `mt6789.dts` (clocks, power-domains, supplies, OPP table, `mediatek,fhctl`, no interconnect)

**Burst timeline** [derived from the code above, guess on the workload]:
- Idle starts at phase p of the 32 ms poll. Polls come 32-p and 64-p ms later; runtime suspend comes at 50 ms. A poll with no busy time selects the lowest OPP. So in a bit more than half of the cases the GPU sleeps at 390 MHz, otherwise somewhere between (the first poll after idle scales by the partial load).
- Swipe starts: first job resumes the device, first poll 32 ms later. If the load in that window is above 30 % (it is when a frame needs more than 5 ms of GPU at 390 MHz) the next OPP is the cap. If the first window caught only the tail of a frame it takes one more poll. **Top frequency 32 to about 59 ms after the first job, at 390 MHz until then.**
- The transition itself (2 voltage writes of 137.5 mV and 62.5 mV plus the hop) is well under a millisecond of work plus the firmware's answer [guess].

### 2.2 Power

- Autosuspend delay **50 ms**. [source] `PF/panfrost_drv.c:645-649`
- MT6789 data: `GPU_PM_RT | GPU_PM_SUPPLIES_FIRST`, two domains (MFG2, MFG3; parents MFG1, MFG0), linked with `DL_FLAG_PM_RUNTIME`, so the domains go off with the device. The two supplies stay enabled. [source] `PF/panfrost_drv.c:757-775`, `PF/panfrost_device.c:180-200`; [doc] `k-panfrost-dvfs.md` section 8 item 8
- Runtime suspend: stop devfreq, mask interrupts, power off shader, tiler, L2, gate BG3D, assert reset. Runtime resume: reset deassert, clocks, **soft reset**, L2 / shader / tiler power-on (polled), **all address spaces forgotten** (`panfrost_mmu_reset`), interrupts on, devfreq resumed. [source] `PF/panfrost_device.c:422-488`, `PF/panfrost_gpu.c:60-102,409-462`, `PF/panfrost_mmu.c:333-354`
- Domain power-on in the vendor driver: per domain PWR_ON, poll (10 us steps), `udelay(50)`, second stage, release, SRAM poll, bus protection (4 steps for MFG1). [source] `KDM/drivers/soc/mediatek/mtk-scpsys.c:610-690`, `mtk-scpsys-mt6789.c:89-131,255-256`
- Estimate [guess]: 0.6 to 1.5 ms from the first job after an idle gap of more than 50 ms to the job running. The blob pays a similar sequence plus two regulator enables after only 10 ms of idle.
- The device is resumed inside the scheduler's run-job work (`pm_runtime_get_sync` in `panfrost_job_hw_submit`). [source] `PF/panfrost_job.c:207`

### 2.3 Jobs, scheduler, interrupts

- One `drm_gpu_scheduler` per slot, `DRM_SCHED_PRIORITY_COUNT` run queues, credit limit 2 (this GPU has job-chain disambiguation), hang limit 0, **timeout 500 ms**, `submit_wq = NULL`. [source] `PF/panfrost_job.c:25,834-842,872-878`
- With `submit_wq = NULL` the scheduler makes its own **ordered workqueue with `WQ_MEM_RECLAIM` only**: normal priority, unbound. Running a job is a work item (`drm_sched_run_job_work`). [source] `SCHED/sched_main.c:372-375,1176-1227,1282-1296`
- Job interrupt: hard handler only masks and wakes the **interrupt thread**; the thread handles completions, signals the fence, drops the PM reference, unmasks. [source] `PF/panfrost_job.c:480-492,595-607,800-829,855-859`
- Dependent job: the fence signal runs `drm_sched_job_done` (credit back, finished fence, free work) and the waiting entity's callback `drm_sched_entity_wakeup` -> `queue_work(submit_wq)`. So **job done -> interrupt thread wake-up -> workqueue worker wake-up -> `run_job` -> registers**. [source] `SCHED/sched_main.c:405-423,1028-1036`, `SCHED/sched_entity.c:417-460`
- **Every file has NORMAL priority** on all slots. [source] `PF/panfrost_job.c:912-928`. uAPI 1.5 (contexts with priority) is on another branch, not in this tree. [doc] `PARITY-TICKETS.md` KP-01, KP-02
- No time slicing, no soft stop for fairness or priority (soft stop exists only in the reset path). A running job runs to its end or to the 500 ms timeout. [source] `PF/panfrost_job.c:446-452,630-738,740-784`
- Slot configuration per job: thread priority 8, **start flush clean+invalidate, end flush clean+invalidate, always**; flush reduction when the hardware has it. `CLEAN_ONLY_SAFE` is in the G57 feature list but not used here. [source] `PF/panfrost_job.c:222-238`, `PF/panfrost_features.h:112-122`
- Flush id: read at submit only when the device is *in use* (a job already holds a PM reference), else 0. [source] `PF/panfrost_drv.c:268`, `PF/panfrost_gpu.c:510-524`
- Implicit synchronisation: every BO of a job is treated as written: all fences of the BO become dependencies and the job's finished fence is added as a write fence. [source] `PF/panfrost_job.c:261-290,292-328`

**What Mesa does with that** [source] `MESA/src/gallium/drivers/panfrost/pan_jm.c:109-146,177-214,416-419`:
- A batch is two submits: vertex/tiler (slot 1), then fragment (slot 0). The fragment job gets **no explicit dependency**; the comment says "there will be an implicit dep between them".
- Both submits carry the same BO list, and every job of the process carries `dev->tiler_heap` (when it has tiler work) and `dev->sample_positions`.
- Every batch's tiler context points at the whole of the one device-wide heap (`heap.base = heap.bottom = start`).
- Result with the kernel rule above: within one process the order is strictly T1 -> F1 -> T2 -> F2 ..., each waiting for the previous one's *finished* fence (same-entity fences are skipped, `SCHED/sched_entity.c:423-432`; T(n+1) waits for F(n), which is on another scheduler). The two slots never run together for one process, the second hardware entry of a slot is never used by one process, and each of the two hand-offs per batch takes the thread-plus-workqueue path. The serialisation is *required* by the single heap: T(n+1) would overwrite the polygon lists F(n) reads.
- The blob allocates its tiler heap per pass through JIT atoms ([doc] `job-construction.md:377-378`, core_req 0x209), so it can overlap; whether it does is for the capture to show.

### 2.4 MMU

- Per job: `panfrost_mmu_as_get()`; when the context already has an address space it is a counter and a list move, **no hardware access**. [source] `PF/panfrost_mmu.c:261-292`
- A new or evicted context: `FLUSH_MEM` on the address space and an `UPDATE` (`panfrost_mmu_enable`). That happens for every context once after each runtime resume. Eviction (LRU) only when more contexts than hardware address spaces are in use. [source] `PF/panfrost_mmu.c:166-188,294-320,333-354`
- Compositor and clients have different address spaces at the same time; the slot configuration names the one of the job. There is no switch cost. [source] `PF/panfrost_job.c:215-235`
- BO map and unmap each end in `AS_COMMAND_FLUSH_PT` over the range when the GPU is awake ("flush all L2 caches then issue a flush region command"), under `as_lock`, with a polled wait. [source] `PF/panfrost_mmu.c:102-164,377-391,421,482`, `PF/panfrost_regs.h:288-291`
- Pages: 4 KiB or 2 MiB blocks, but a 2 MiB block needs 2 MiB of contiguous, aligned memory, which shmem without huge pages does not give. [source] `PF/panfrost_mmu.c:356-375,752-754`. kbase has 2 MiB support (`LARGE_PAGE_SUPPORT`, default y in its Kconfig; whether this build has it on is not established). [source] `KB/Kconfig:183-195`, `KB/Kbuild-mtk-custom-env:64`
- Tiler heap grows by page fault, 2 MiB at a time (512 page allocations, a table, a DMA map) in the MMU interrupt thread; the pages then stay. [source] `PF/panfrost_mmu.c:542-655`
- CPU mappings of BOs are write-combined (uncached) because the device is not DMA-coherent. Cached mappings need uAPI 1.6. [source] `PF/panfrost_gem.c:262`, `PF/panfrost_drv.c:625`; [doc] `PARITY-TICKETS.md` KP-01

### 2.5 Memory pressure

- Mesa marks cached BOs DONTNEED; the shrinker purges them (unmap, truncate). Count and scan use `mutex_trylock`, purge uses trylocks on the BO. [source] `PF/panfrost_gem_shrinker.c:18-90`
- The MADVISE ioctl takes the same `shrinker_lock` unconditionally, so a render thread that returns or reuses a cached BO waits while a scan is purging. [source] `PF/panfrost_drv.c:394-452`
- After a purge the next allocations miss Mesa's cache: fresh pages (zeroed) and a DMA map with a cache sync over the whole BO.

### 2.6 CPU side in mode K

- Modules not loaded in K: gpufreq, ged, kbase, `mtk_gpu_qos`, `mtk_gpu_power_throttling`, **FPSGO**, vip_engine, vcodec-sys-api. [source] `PORT/modules/panfrost.vendor_dlkm.exclude`
- Still there in K: the Android container, the MediaTek power HAL (only the composer, the picture-quality service and gpuserv are disabled), `touch_boost.ko`. [source] `PORT/overlay/system/usr/share/t70pro/panfrost/init.disabled.rc:12,19,43`, `PORT/modules/vendor_dlkm.modules.load:150`
- repowerd (this port's build): binder booster to the AIDL power HAL (INTERACTION, LAUNCH), `uclamp.min` 40 % for Lomiri and its compositor and the front app, 20 % for the keyboard. Same in both modes. [source] `PORT/host/build-debs.sh:9-17`, `PORT/overlay/system/etc/deviceinfo/devices/T70Pro.yaml:52-63`. In K the compositor *is* the `lomiri` process; whether the greeter is covered is not established.
- Touch boost: A55 floor 1.8 GHz, A76 floor 2.0 GHz for 200 ms from each finger down. [source] `PORT/overlay/system/usr/libexec/t70pro/cpu-tune:13-14,86-92`
- **`sched_util_clamp_min_rt_default = 0`** (the stock value): real-time threads, threaded interrupts included, do not raise their cluster's frequency. [source] `PORT/overlay/system/usr/libexec/t70pro/cpu-tune:7-9,83`. Harmless for kbase (hard interrupt). In K the panfrost job thread is such a thread.
- No interrupt affinity or per-thread settings for panfrost anywhere in the port (searched `overlay/` and `host/` for `smp_affinity`, `affinity`, `uclamp`: only the lines above). [source]
- The power HAL's GPU writes (`/sys/kernel/ged/hal/*`) have no target in K. What INTERACTION sets is closed code. [doc] `cpu-perf-plan.md:72,80`

---

## 3. Items

### K-01 Clock at the start of a burst, and the policy that beats GED

**Problem.** Section 2.1 timeline: 2 to 4 frames at 390 MHz at the start of each interaction after more than about 50 ms of rest. 921/390 = 2.36, 1003/390 = 2.57. The K round measured nothing about frames ([doc] `k-ui-audit/RAW.json` KL-4: "about 4 ms per full-screen pass at 390 MHz" is itself unproven, and Lomiri frames are more than 2 job interrupts each), so whether those frames miss is not known; if a frame needs 8 to 12 ms of GPU at 390 MHz it does [guess].

**Policy that is at least as fast as GED in a burst and in steady state.**
- *Burst.* GED at its best (stock Android) reaches the top in about 13 to 26 ms; GED as it probably runs on Ubuntu Touch needs more than a second (section 1.3). To be at least as fast in every case, do not ramp at all:
  - **P1 (recommended default in K): floor = cap while the display is on.** `min_freq` of the devfreq device set to the cap (sysfs, or a second module parameter next to `devfreq_max_mhz`, a PM QoS min request). Thermal and `gpu-max` still win because devfreq clamps min to max (`devfreq.c:158-159`). The tablet is always on external power; an idle GPU is power-gated after 50 ms whatever the OPP, so the cost is the higher rail voltage only. Side effect: almost no frequency changes (a handful per screen on/off), so almost no hops with interrupts off and almost no exposure to the safe point.
  - P2 (if power matters later): boost on wake. In `panfrost_devfreq_resume()` (it runs with the first job after an idle gap) queue a min-frequency request at the cap for about 250 ms, then let the governor decide. Also stop the governor from walking down while the GPU is idle (a window with no busy time carries no information about the next burst).
  - P3: a kernel input handler that makes the same request at finger down (the mirror of `touch_boost.ko`); the touch precedes the first frame by 10 to 20 ms, enough for the two voltage writes and the hop.
- *Steady state.* Keep simple_ondemand at 30 / 5: it holds the load at 25 to 30 %, i.e. at least 3.3x the GPU time headroom per frame, where GED's loading policy aims at about 70 % (1.4x). Halve the poll to 16 ms if P1 is not used.
- *Top.* K-02.

**Before device.** P1 as a port change (a line in the K start-up that writes `min_freq`, plus display-off handling if wanted), or as a kernel parameter; unit-test with the existing host model (`k-panfrost-dvfs/simtest`) that a floor above the cap is clamped and that the safe point still reports the lowest OPP.

**On device.** `trans_stat` and `cur_freq` during a swipe with and without the floor; frame intervals from `drm:drm_vblank_event_delivered`; in H the same swipe with `/sys/kernel/ged/hal/current_freqency`, `gpu_utilization`, `ged_kpi`, `loading_stride_size`, `fallback_interval` and the `ged:GPU_DVFS__*` trace events, to learn what GED really does on Ubuntu Touch.

### K-02 Top frequency: 921 MHz against the blob's 1003 MHz (1100 MHz on an MT6789T)

- [source] `PF/panfrost_mt6789.c:797`, `GF/gpufreq_mt6789.c:3203-3206`. 921/1003 = 0.918.
- Closing it = `gpu-max full` as the default after the post-divider path has passed the sweep on the tablet and the thermal check at 856 mV under charge. Until then the gap is a known 8.2 % of peak clock (16 % on an MT6789T).
- Throughput benchmarks run at 100 % load, where GED also ends at its top, so this is the first-order kernel term for benchmark parity.
- Risk: a failed hop across the boundary -> safe point (at most 238 MHz) until reboot. With P1 the boundary is crossed only at display on/off.
- On device: `dmesg | grep panfrost` (segment line: MT6789 or MT6789T), `t70-panfrost-dvfs-check.sh --sweep` at 962 and full ([doc] `k-panfrost-dvfs.md` section 3), then glmark2 at 921 against 1003.

### K-03 DRAM step is not GPU-driven in K

- H: section 1.5. K: `mtk_gpu_qos.ko` is excluded and panfrost asks for nothing. DRAM then follows the CPU side (cm_mgr), the display, the LAUNCH scene and `perf-max`.
- Size unknown. A full-screen target is 12.5 MB per pass; a few passes plus texture reads at 60 fps is some GB/s [guess], which a low DRAM step may not have to spare. kmscube at 37 fps on a trivial scene in the one K boot is not explained by shader speed and fits a bandwidth or commit-path limit [guess].
- Test that already exists: `t70-panfrost-dvfs-check.sh --ddr-top` (frames with and without the DRAM floor). [doc] `k-panfrost-dvfs.md` section 6
- Fixes, cheapest first: (a) hold the DRAM floor while the display is on in K (`/sys/class/devfreq/mtk-dvfsrc-devfreq/userspace/set_freq`, as `perf-max` does, `PORT/overlay/system/usr/libexec/t70pro/perf-max:83-88`); (b) `interconnects` on the panfrost node with `opp-peak-kBps` per OPP, no driver code ([doc] same section) once (a) has shown which step is needed; (c) a request tied to busy/idle in `panfrost_devfreq_record_busy/idle`.
- On device: `cur_freq` and `trans_stat` of `mtk-dvfsrc-devfreq` during the same GPU load in H and in K.

### K-04 Job hand-off: interrupt thread plus normal-priority workqueue against a hard interrupt

- H: next job written to the hardware inside the interrupt (section 1.4). K: two wake-ups (section 2.3). At least two hand-offs per frame for a two-pass frame (T->F twice; with K-05 also F->T), plus the wake-up of the thread waiting in the flip.
- Estimate per hand-off [guess]: 0.1 to 0.3 ms when the CPUs are awake and fast; more when the interrupt's CPU is a little core at its lowest frequency or the worker lands on an idle core (K-09); milliseconds in the tail. Per 16.7 ms frame that is 0.2 to 1 ms typical. Per 2 to 4 ms benchmark frame it is 5 to 30 %.
- Fixes:
  1. `drm_sched_init()` with an own `alloc_ordered_workqueue("panfrost-js", WQ_HIGHPRI)` per slot instead of NULL (`PF/panfrost_job.c:872-878`). A few lines.
  2. CPU idle latency request while jobs are in flight (`cpu_latency_qos`), released with the autosuspend. A few lines.
  3. Complete "done" events in the hard handler and keep the thread for faults (the fence callbacks used here only queue work, which is allowed there). Removes one of the two wake-ups. Needs care with `job_lock` (becomes an irqsave lock everywhere).
  4. With K-05: start the dependent fragment job from the completion path instead of through the scheduler's work. Larger; only if 1 to 3 are not enough.
- Before device: 1 and 2 are mechanical; build and run under the Mesa drm-shim / QEMU for lock checks (lockdep). 3 needs a lockdep run with real interrupts (device).
- On device: tracefs `irq:irq_handler_entry` (panfrost-job) -> `gpu_scheduler:drm_run_job` deltas, `gpu_scheduler:drm_sched_process_job`, `sched:sched_wakeup` of `irq/*-panfrost-job` and the `pan_js` workers, `power:cpu_idle`; before and after.

### K-05 All jobs of a process run strictly one after another

- Section 2.3. Kernel rule (every BO written) plus Mesa's single tiler heap and shared `sample_positions` BO.
- Effect: none on a 60 Hz UI whose GPU is idle between frames, except that it doubles the number of hand-offs that matter (F(n) -> T(n+1) when frames are back to back). On throughput benchmarks: no overlap of vertex/tiler work with the previous frame's fragment work, 5 to 20 % on geometry-heavy scenes [guess], and the hand-off cost of K-04 on every job.
- Closing it is kernel and Mesa together: (kernel) per-BO read/write or "no implicit sync" in the submit, or skip implicit dependencies for BOs that were never exported, plus an explicit dependency from the fragment job to its tiler job; (Mesa) two tiler heaps used alternately (or per-batch chunks) and the explicit dependency. The uAPI part should ride on the 1.3 -> 1.6 backport branch.
- On device: the boot-A capture shows whether the blob overlaps slots (two slots active at once in the atom timeline).

### K-06 Compositor is not prioritised; no preemption

- [source] `PF/panfrost_job.c:912-928`. [doc] KP-01, KP-02.
- With equal priority the scheduler is FIFO across files, and one client job may already be in the slot's second hardware entry: the compositor waits for up to two client fragment jobs. No soft stop, so a 100 ms client job is a 100 ms stall (kbase would soft-stop it after 100 to 200 ms at equal priority, at once for a higher priority).
- Parity today: probably equal, because nothing shows that Mir asks the blob for a priority either [guess; the boot-A capture has `prio` per atom].
- For the 60 fps floor under client load: uAPI 1.5 in the image (KP-01), `EGL_IMG_context_priority` HIGH in qtmir/Mir (KP-02), and in the kernel do not put a lower-priority job into a slot's second entry while a higher-priority entity has work pending. Priority soft stop is a larger step (the STOPPED path exists, `PF/panfrost_job.c:446-452`).
- On device: glmark2 in a window as load, flip intervals of the shell with and without the priority.

### K-07 Power-up after idle

- Parity or better (50 ms against 10 ms; no regulator enables). Cost of a wake 0.6 to 1.5 ms [guess], once per burst.
- Optional, since power is not the constraint: `power/autosuspend_delay_ms` of the GPU device to 500 to 1000 ms (sysfs, no kernel change) so typing and 30 fps content never power-cycle; or start the resume at submit time instead of in the run-job work.
- On device: `rpm:rpm_resume` / `rpm_return_int` for `13000000.gpu`, function_graph on `panfrost_device_runtime_resume` and `scpsys_power_on`.

### K-08 Cache flush at job boundaries

- panfrost: clean+invalidate at start and end of every job; kbase: clean only at the end on this GPU, nothing when user space says so (sections 1.4, 2.3).
- Effect unknown [guess: low single digits on throughput; the L2 contents written by the tiler job are thrown away before the fragment job reads them].
- Fix candidate: end flush `CLEAN` when `HW_FEATURE_CLEAN_ONLY_SAFE`, and read the flush id whenever the device is active, as kbase does. Correctness risk (stale cache = corruption), so only together and only with dEQP and image comparison on the tablet. The exact meaning of flush id 0 is not confirmed from documentation here [guess].
- First step is free: read the blob's `core_req` flags and slot configuration from the boot-A capture.

### K-09 The CPUs that serve the GPU in K

- Section 2.6. The job interrupt goes where the GIC sends it (no affinity set: CPU0, an A55, by default [guess]); its thread is real-time with no frequency boost; the scheduler's workers are ordinary tasks that energy-aware scheduling puts on little cores [guess].
- repowerd's boosts, the power HAL and touch boost are alive in K; FPSGO is absent in K and idle in H, so there is no blob-side CPU advantage on Ubuntu Touch. [source]/[doc] as in 2.6
- Fixes in the port (no kernel build): at panfrost load set the job interrupt's affinity to the A76s (or to the cores Lomiri runs on) and give `irq/*-panfrost-job`, `irq/*-panfrost-mmu` a `uclamp.min` (root can set it on kernel threads); make sure repowerd's uclamp also reaches the greeter in K.
- On device: `/proc/interrupts` per CPU for panfrost-job, `ps -eLo pid,psr,cls,rtprio,comm | grep -e panfrost -e pan_js`, cluster frequencies during a swipe.

### K-10 Memory path

- 4 KiB GPU pages (2 MiB needs the huge-page shmem mount that newer kernels added for DRM; a backport), uncached CPU mappings (uAPI 1.6, KP-01), BO allocation cost after a purge, MADVISE behind the shrinker lock, heap growth by fault (sections 2.4, 2.5).
- UI effect small; throughput low single digits for 2 MiB pages on large targets [guess]; CPU reads of GPU memory (read-back, screenshots) are many times slower until 1.6.
- On device: `dmesg | grep Purging`; kbase side `large page` state from `/sys/kernel/debug/mali0/` (mem pools).

### K-11 Frequency changes: cost and the safe point

- Each change is a hop with interrupts off on one CPU for as long as the firmware takes (bounded at 10 ms by the polling call), in both modes. A change that fails parks the GPU at 238 MHz or less until reboot (panfrost only; deliberate).
- Fewer changes is the fix: P1 of K-01.
- On device: duration of `clk_set_rate` in `panfrost_mt6789_set_clock` (the code already times it, `PF/panfrost_mt6789.c:400-402`); log it at debug level for one run.

---

## 4. What to capture on the tablet (one H boot, one K boot)

H (blob) baseline, during the same three workloads (10 s swipe in the app drawer, an app start, glmark2 / vkmark):
- gpufreq's procfs entries `gpufreq_status` and `gpu_working_opp_table` (segment, working table, current OPP; names from `GF/gpufreq_debug.c:1355-1357`, directory is `GPUFREQ_DIR_NAME`)
- `/sys/kernel/ged/hal/`: `current_freqency`, `gpu_utilization`, `ged_kpi`, `loading_stride_size`, `fallback_interval`, `timer_base_dvfs_margin`, `dvfs_margin_value`, `opp_logs`, `gpu_power_state`
- trace events of system `ged` (`GPU_DVFS__Frequency`, `GPU_DVFS__Loading`, `GPU_DVFS__Policy__Loading_based__*`)
- `mtk-dvfsrc-devfreq` `cur_freq`, `trans_stat`
- the kbase job capture (already planned): `core_req`, `prio`, slot overlap, flush flags
- frame intervals (same method as K)

K (panfrost):
- devfreq `trans_stat`, `cur_freq`, `max_freq`, `min_freq`; `/sys/module/panfrost/parameters/devfreq_max_mhz`
- tracefs: `gpu_scheduler:*`, `irq:irq_handler_entry/exit`, `sched:sched_wakeup`, `sched:sched_switch` (filter panfrost thread and pan_js workers), `power:cpu_idle`, `power:cpu_frequency`, `rpm:*` for the GPU device, `drm:drm_vblank_event_delivered`
- `mtk-dvfsrc-devfreq` as above; `--ddr-top` A/B
- A/B runs: floor on/off (K-01), `gpu-max` 921/full (K-02), DRAM floor (K-03), interrupt affinity and uclamp (K-09), autosuspend delay (K-07)

All of it must go to files that survive a reset (the port's `/var/log/t70pro-gpu/` pattern), since a K round is expensive.

---

## 5. Open questions

1. Does GED get frame timestamps in mode H on Ubuntu Touch, or does it run on the 100 ms loading timer only? (decides how high the "blob" bar is for bursts)
2. MT6789 or MT6789T? (blob top 1003 or 1100 MHz)
3. DRAM step during GPU load in H and in K.
4. Does the blob set `SKIP_CACHE_START/END`, a context priority, and does it overlap slots 0 and 1 across frames?
5. Real per-hand-off latency in K and where the job interrupt and the workers run.
6. Does the post-divider path (962 MHz and up) work on the tablet, and what does the GPU zone do at 1003 MHz under charge?
7. Is kbase's 2 MiB page support on in this build?
8. Is Lomiri's greeter covered by repowerd's uclamp in K?
