# Job ordering round (feat/hw-hardening driver)

```
sudo ./drivers/<this driver>/hw-round.sh            # ~5 min; results in /var/log/panvk-device-tests/<time>-hw-round/
sudo ./run-on-device.sh drivers/<this driver>/panfrost_icd.json --quick   # the usual first contact, same driver
```

Run it with nothing else using the GPU, in the panfrost GPU configuration
of the port. Each test runs under `PANVK_DEBUG=sync` (every submission is
waited for, so a fault shows up with the submission that caused it), once
per set of job ordering switches. Read `SUMMARY.txt` first: one line per
set and test, with the verdict and the number of kernel GPU messages.

## What the switches do

| Set | Effect |
|---|---|
| `plain` | The driver as it is. |
| `jm_no_prefetch` | Suppress Prefetch on every job of the vertex/tiler/compute chain. |
| `jm_flush` | A CACHE_FLUSH job in front of every job that is made to wait for another one (dependency or barrier); the job waits for the flush. It cleans and invalidates the shader core, job manager and L2 caches; in front of a MALLOC_VERTEX job it also cleans and invalidates the tiler caches and waits for the previous MALLOC_VERTEX job, so no tiler job runs during it. |
| `jm_split` | The helper of an indirect draw of the application and the patcher of an indirect dispatch end their batch; the jobs they patch run in the next batch. Geometry shader draws keep their chain. |
| all three | Everything at once. |

The driver only relies on the switches being unnecessary; they are a way
to locate a problem, not a fix. Details: `src/panfrost/vulkan/jm/panvk_cmd_jobs.h`.

## Reading the table

1. `tri-clear`, `tri-tri`, `tri-compute` must be OK under `plain` before
   anything else means something. If `tri-clear` fails, the problem is in
   the framebuffer/fragment path, not in job ordering. If only `tri-tri`
   fails: draw path (MALLOC_VERTEX job, varyings, tiler context); compare
   with `idvs`.
2. `resubmit` under `plain`:
   - OK: indirect draws, per-instance attributes with firstInstance and
     an indirect dispatch work, and give the same result three times.
   - WRONG only from submission 2 on: something patched on the GPU is not
     restored or is accumulated across submissions. Look at which part
     differs (columns of the top half = indirect draw, bottom = indexed
     indirect and direct draw, data = indirect dispatch).
   - WRONG from submission 1 on, OK with one of the switches: the patcher
     and the patched job are not ordered the way rule 4 of
     `panvk_cmd_jobs.h` assumes. Which switch fixes it tells what is
     missing:
     - `jm_no_prefetch` alone: the job manager prefetches further than one
       job ahead (Suppress Prefetch must cover more jobs).
     - `jm_flush` alone: what the compute job writes is not seen by the job
       manager / tiler without a cache flush.
     - only `jm_split`: neither, the batch boundary (kernel flush, separate
       submission) is what helps.
     - none of them: not an ordering problem; look at the pandecode dump
       in `trace/resubmit` and at the kernel messages.
   - A set with `jm_flush` faults where `plain` does not: the CACHE_FLUSH
     job itself is the problem (no upstream driver puts one in a
     vertex/tiler/compute chain); that set says nothing about ordering
     then, use the others.
3. `smoke` covers every command type; its readback values are printed,
   not checked. A difference in verdict between sets is what matters.
4. `idvs`: varying layouts, points with and without gl_PointSize, lines.
   Nothing is checked on the result; it must complete without a fault. The
   same draws were compared with the panfrost gallium driver on the shim
   (identical vertex packet layouts except that PanVK keeps a varying the
   fragment shader does not read).
5. Any line with kernel GPU messages: open `<set>/<test>/dmesg.txt.gpu`.
   `js fault ... head=0x...` gives the job; with `PANVK_DEBUG=sync` the
   faulting submission is the last one the test made.

## Also record

- `info/system.txt`: `TEXTURE_FEATURES0..3` (BC formats), `GPU_PROD_ID`,
  core and tiler features as the kernel reports them.
- `info/vulkaninfo.txt`: the feature and limit list of this build on the
  real GPU.
- The `trace/` dumps (`sync,trace`) of `tri-tri` and `resubmit`: the job
  chains as submitted, with the GPU-written fields after completion.

## Then

`run-on-device.sh` with this driver: the dEQP stages cover blend,
depth/stencil, dynamic state and multiview, which is what the kept
blend/depth-stencil/draw descriptors of this branch could get wrong if a
state change were missing from their dirty lists.
