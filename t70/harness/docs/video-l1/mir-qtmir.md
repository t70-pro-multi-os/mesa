# mir-qtmir: Mir and qtmir for mode K (integration + review fixes)

Notes of this run (diary; the repositories hold only what the code does).

## Repositories, branches (builder, local only, nothing pushed or fetched)

| | path | branch | base | tip |
|---|---|---|---|---|
| Mir packaging | /home/builder/src/wt/mir2-integration (clone of mir2-kms-l1) | t70pro-kms-integration | 3388e07 (contains 00e16b0) | 9b0b636dbc10716b259455c35fe9157fc17b0db6 |
| qtmir | /home/builder/src/wt/qtmir-integration (clone of qtmir-kms-video) | t70pro-kms-integration | 37544621 + e2a69d56 | 27f745d3a36de00ed25e48cead6fa695d1c1002c |

### qtmir: how 37544621 got into the clone
The pinned tip 37544621 (display power, +t70pro11) was in no full local clone. Only
~/scratch/trace-qtmir (someone else's blob:none partial clone) had its commits and trees,
with 5 intermediate blobs missing. Copied commits/trees/blobs with `git cat-file | git
hash-object -w` (GIT_NO_LAZY_FETCH=1, no network), then rebuilt the 5 missing blobs by
applying the obvious inverse edits and checking each against its git hash (all five matched:
5df9c5f0, 08c52bbe, d0553194, 3a41effb, d085950b). `git rev-list --objects --missing=print
--all` = 0 missing: the clone is complete. Unreachable loose objects left by the reviewer's
`git merge-tree --write-tree` were pruned with `git gc --prune=now` (0 loose objects).

### qtmir: merge, not rebase
origin/t70pro-kms-video already points at e2a69d56 (on GitHub), so the video commits exist on
a remote: merged 37544621 into a branch at e2a69d56 (as the three earlier "Merge t70pro"
commits did) instead of rewriting them. Only debian/changelog conflicted textually. Reviewed
the semantic overlap (PlatformScreen, ScreenPlatformWindow, ScreensModel) - see the merge
message. One real cross-series bug found, fixed on the Mir side (4015): with the output
surface kept across a display off/on, the new atomic-kms sink never learned the content
format (it is noted only in GBMDisplayAllocator::make_surface) and refused every buffer for
the plane below -> protected video black after the first display-off.

## Mir
Same situation: origin/t70pro-kms-l1 = 3388e07 is on the remote, and it already merges 00e16b0
(c515f4b). New commits on top. Patch numbers: 4015 (L1 series), 6001-6003 (new range for the
compositor switches). Public patches not renumbered. 4014's header had a "Syntax-checked only
... not run" paragraph (log text): removed in its own commit.

Switches (all default off):
- MIR_GBM_KMS_DEFER_FLIP_WAIT = off | always | measured (6001; gbm-kms only: atomic-kms commits
  are blocking, the switch does nothing there)
- MIR_WAYLAND_WAIT_FOR_CLIENT_GPU = off | on (100 ms) | <ms up to 1000> (6002)
- MIR_DMABUF_HIDE_WIDE_AFBC = 1 | on (6003)

## Review findings addressed (review:mir-qtmir)
- Major 1 (6002 synchronized subsurfaces): `may_hold_commit()` returns false when `synchronized()`
  is true or any child subsurface is synchronized; `WlSubsurface::commit()` flushes any held
  commit on its parent (`parent.value().apply_held_commit()`) before caching child state.
  Verified in the VM with `fence-client --subsurface sync` (714 frames, 8.4 ms avg, 0 stalls,
  neither child nor parent held) and `--subsurface desync` (104 frames, 58.0 ms avg, 0 stalls,
  both held cleanly).
- Major 2 (6001 measured mode idle time): added `StartedFrame` interface implemented by
  `GBMBoFramebuffer`; gbm-kms output surface marks its first `make_current()` after `commit()`
  and stores it on the claimed framebuffer; `DisplaySink::post()` measures from `frame_started`
  to `flip_scheduled_at` minus `waited_for_flip_before`, ignoring frames without a start mark
  or longer than 4 periods. Added unit tests covering sparse 30 fps frames (`measured_does_not_count_the_time_the_renderer_has_nothing_to_draw`),
  previous-flip wait subtraction, and unmarked framebuffers.
- Minor 3 (6002 wl_buffer destroyed while held): buffer is now imported at commit time
  (`WlSurface::import_buffer()`) and stored in `WlSurfaceState::imported_buffer` (and updated
  together with `buffer` in `update_from()` and `WlSubsurface::commit()`). Verified with
  `fence-client --destroy-after-commit --delay 50` (104 frames, 58.0 ms avg, 0 stalls).
- Minor 4 (6002 role-state description & superseding unready held commit): patch description and
  comments narrowed to accurately state that role state and subsurface order take effect with
  the held commit; a newer commit arriving while the held buffer is still unready now supersedes
  it (`supersede_held_commit()` merges held state including opaque_region and surface_spec into
  pending, releases the superseded buffer unless kept, and keeps the original deadline).
  Verified with `fence-client --unthrottled --delay 50` (335 frames, 333 releases, 37 callbacks
  at 100 ms deadline intervals, 0 stalls).
- Minor 5 (4015 past-tense text): rewritten in present tense in both patch header and commit
  message (`cccf96f`).
- Minor 6 (qtmir text-rule items): fixed in new commit `97a58987` on `t70pro-kms-integration`
  without rewriting published commits (`debian/changelog`, `platformscreen.cpp`,
  `screenplatformwindow.cpp`, `SurfaceItemGeometry/CMakeLists.txt`, `protectedcontent_test.cpp`).
- Minor 7 (VM evidence gap for 6002): repeated encrypted login from a clean boot with ONLY
  `MIR_WAYLAND_WAIT_FOR_CLIENT_GPU=on` (both greeter and session Lomiri had the env var,
  `T70_QEMU_KMS ok`, drawer opened on swipe with distinct screenshots, 0 held commits for
  llvmpipe desktop clients), logged held commits with `wl_surface@<id>` and client pid, and
  exercised sync/desync subsurface, destroy-after-commit, and unthrottled fence-client runs.
- Minor 8 (mode-H regression risk from qtmir video branch): recorded under `What only the
  tablet can show` and `full_build_must_confirm` below.
- Minor 9 (6001 atomic-kms parity gap): recorded under `Owner decisions / parity gaps` below.
- Minor 10 (qtmir Build-Depends): versioned `libmirserver-dev` in `debian/control` to
  `(>= 2.28.0-2ubports1+0~20261127142639.7+ubports26.04.1~1.gbpbb509f+t70pro12)` in commit
  `27f745d3`, and built qtmir against the newly built Mir `+t70pro12` packages.
- Minor 11 (6001 wall-clock test flakiness): injected `mir::time::Clock` into `DisplaySink`
  (defaulting to `SteadyClock`), and switched `MesaDisplaySinkTest` measured tests to
  `AdvanceableClock`.

## Final commits (builder, local only)
- Mir packaging, `/home/builder/src/wt/mir2-integration`, branch `t70pro-kms-integration`,
  tip `9b0b636dbc10716b259455c35fe9157fc17b0db6` (fast-forward of `3388e07` = `origin/t70pro-kms-l1`,
  which contains `00e16b0` = `origin/t70pro`):
  - `4a31a32` debian/patches/4014: the description says what the patch does
  - `cccf96f` debian/patches/4015: an atomic-kms output's content format outlives its sinks
  - `055c162` debian/patches/6001: the gbm-kms page flip wait may follow how long frames take
  - `3df8889` debian/patches/6002: a dma-buf commit may wait for the client's GPU
  - `0890e22` debian/patches/6003: the 32x8 AFBC modifiers may be left out of linux-dmabuf
  - `9b0b636` debian/changelog: +t70pro12
  Version `2.28.0-2ubports1+0~20261127142639.7+ubports26.04.1~1.gbpbb509f+t70pro12`.
- qtmir, `/home/builder/src/wt/qtmir-integration`, branch `t70pro-kms-integration`,
  tip `27f745d3a36de00ed25e48cead6fa695d1c1002c` (extends merge `1501ffd5` of `e2a69d56` and `37544621`):
  - `1501ffd5` Merge t70pro (37544621, t70pro11: the scene graph outlives a display-off)
  - `97a58987` Comments and changelog say what the code does
  - `27f745d3` debian/control: built against the Mir that places passed-through buffers
  Version `0.7.2+0~20261128191006.97+ubports26.04.1~1.gbp325ac7+t70pro12`.
- Pins for `host/build-debs.sh` (move both in one commit after pushing both branches):
  - `mir_packaging_rev=9b0b636dbc10716b259455c35fe9157fc17b0db6`
  - `qtmir_rev=27f745d3a36de00ed25e48cead6fa695d1c1002c`

## Build and unit tests (final tips `9b0b636` and `27f745d3`)
- Package build via `flock /home/builder/.cache/t70pro/debs-build.lock ~/scratch/l1-build/build-debs.sh ~/scratch/l1-build/debs mir qtmir`
  (log `/home/builder/logs/l1-debs.log`): exit 0; 57 files in `~/scratch/l1-build/debs`, all `+t70pro12`;
  `qtmir` built cleanly against the newly built `libmirserver-dev` `+t70pro12`; 0 compiler warnings in
  touched Mir files.
- Package-built (LTO) unit tests from `l1-debs.log`:
  - `mir_unit_tests`: **2107/2107 passed** (includes `ClientGpuWait` 8/8, `AdvertisedModifiers` 4/4)
  - `mir_unit_tests_atomic-kms`: **135 passed + 1 skipped** (`DmabufProtection.reads_the_exporter_of_a_real_dmabuf`, no `/dev/udmabuf` on builder)
  - `mir_unit_tests_gbm-kms`: exit 134 inside shared chroot due to host bind-mounted `/dev/pts` (`umockdev` `openpty()`);
    run inside private root with fresh devpts (`inroot.sh`): **131/131 passed** (12 `FlipWait` + 6 `MesaDisplaySinkTest` including the clock-injected measured/sparse/wait-subtraction/unmarked tests).
- qtmir unit tests (prior run on `1501ffd5`; commits `97a58987` and `27f745d3` change only comments, changelog, and `debian/control`):
  - mir2-qt5: 7/8 ctest (`SurfaceItemGeometry` 21/21, `SurfaceItemProtected` 34/34)
  - mir2-qt6: 6/7 ctest (`SurfaceItemGeometry` 21/21)
  - mir1-qt5: 12/13 ctest
  - Only failure in all flavours is pre-existing `QtEventFeeder` (identical on base `087f7fac`).

## VM verification (port 2310, updated `+t70pro12` packages)
Image `~/ubuntu-touch-t70pro/out/rootfs.img` with the 20 installed Mir/qtmir packages laid over via
`lay-debugfs.py` (`435` commands, `e2fsck -fn` clean). Evidence in `evidence-fix/`.
Verified Lomiri mapped the updated `graphics-gbm-kms.so.23` (`from its start to its flip`) and
`libmirserver.so.67` (`logged once per surface`).
- Round 1 (autologin, provision, check): `T70_QEMU_KMS ok`, `lomiri: active restarts 0`.
- Round 2 (encrypt `abc123`, stop, start, login `abc123`, check): `T70_QEMU_KMS ok`,
  `home unlocked: Yes`, `session target: ubuntu-touch-session-encrypted.target`, `VTNr=2`,
  `failed mode sets: 0`, `lomiri: active restarts 0`.
- Round 3 (power key display off/on): `dpms=On -> Off -> On`, Lomiri kept same PID (`3390`),
  display recovered cleanly (`03-display-on.png` matches `02-encrypted-session.png`).
- Clean-boot encrypted login with ONLY `MIR_WAYLAND_WAIT_FOR_CLIENT_GPU=on` (bound via early
  `t70pro-gpu-panfrost.service.d` drop-in before lightdm): greeter (`pid=2097`) and session
  (`pid=3350`) both had ONLY `MIR_WAYLAND_WAIT_FOR_CLIENT_GPU=on`; `T70_QEMU_KMS ok`; swipe
  opened drawer (`sw-gpu-wait-clean-1.png != sw-gpu-wait-clean-2.png`); 0 commits held for
  llvmpipe desktop clients (only `fence-client` exercises 6002 in the VM).
- `fence-client` suite under `MIR_WAYLAND_WAIT_FOR_CLIENT_GPU=on` (`sw_sync_vm.ko` + `udmabuf`):
  - `--delay 50 --seconds 6`: `frames=101 callbacks=100 avg=59.5ms max=102.3ms stalls=0 releases=99`
  - `--delay never --seconds 4`: `frames=37 callbacks=36 avg=109.7ms max=125.8ms stalls=0 releases=35` (100 ms timeout logged 10 times with `wl_surface@3 of client pid 4414`, no Lomiri restart)
  - `--delay 0 --seconds 4`: `frames=468 callbacks=467 avg=8.5ms max=27.0ms stalls=0 releases=466`
  - `--subsurface sync --delay 50 --seconds 6`: `frames=714 callbacks=713 avg=8.4ms max=22.2ms stalls=0 releases=1424` (neither sync child nor parent held; zero held logs; child callbacks arrive after each parent commit)
  - `--subsurface desync --delay 50 --seconds 6`: `frames=104 callbacks=103 avg=58.0ms max=75.8ms stalls=0 releases=204` (both `wl_surface@10` and `wl_surface@3` held cleanly)
  - `--destroy-after-commit --delay 50 --seconds 6`: `frames=104 callbacks=103 avg=58.0ms max=70.2ms stalls=0 releases=0` (buffer imported at commit, held 50 ms, no unmap)
  - `--unthrottled --delay 50 --seconds 4`: `frames=335 callbacks=37 avg=7.3ms max=14.7ms stalls=0 releases=333` (superseded buffers released, 100 ms deadline enforced, logged 10 times `99-101 ms`, Lomiri PID unchanged). Note: first run without commit pacing hit libwayland's 4096-byte server-to-client buffer limit (`Data too big for buffer`) and exited without signalling its `sw_sync` timeline (triggering the known `sw_sync_debugfs_release` RCU stall); fixed in `fence-client.c` (10 ms pacing in `--unthrottled` + signal pending fences in `die()`).
- Switch rounds (`l1-env.sh`, encrypted login, `check`, swipe screenshots all distinct, env verified in both greeter & session):
  - `DEFER_FLIP_WAIT=always`: `T70_QEMU_KMS ok`, logged `MIR_GBM_KMS_DEFER_FLIP_WAIT=always`.
  - `DEFER_FLIP_WAIT=measured`: `T70_QEMU_KMS ok`, logged `a frame took 13.6 ms from its start to its flip of a 13.3 ms period; post() leaves the wait for its flip to the next post() (1 changes so far)`.
  - `HIDE_WIDE_AFBC=1`: `T70_QEMU_KMS ok`, logged `AFBC with 32x8 superblocks is not advertised to clients (MIR_DMABUF_HIDE_WIDE_AFBC)`.
  - All three on + power off/on: `T70_QEMU_KMS ok`, all three vars active, Lomiri kept PID `13203` across power cycle (`dpms=On`).
  - All off: `T70_QEMU_KMS ok`, no switch logs; baseline `fence-client --delay 50 --seconds 4`: `frames=436 callbacks=435 avg=9.2ms stalls=0 releases=434`.
- Coredumps in guest: only pre-existing `python3.14` from boot 1; 0 Mir/qtmir/Lomiri crashes.
- VM stopped; `vm-state` (Mac) and `~/scratch/l1-build/vm` (builder) deleted.

## Full build must confirm
- Image built with both pins moved together in one port commit: Mir `+t70pro12` and qtmir `+t70pro12`
  install together and `tests/image-units-check.sh` is clean.
- `tests/qemu-kms.sh check` and encrypted login round on that rebuilt image (this VM run overlaid
  package files onto the existing image).
- Mode-H regression pass with the new qtmir pin (see below).

## What only the tablet can show
- 4015 on mediatek-drm with `mir:atomic-kms`: protected video still shown on the plane below after a
  display off and on (requires the port's L1 environment, handover O-1).
- 6001 on panfrost: flips/s for 17-25 ms frame chains with off/always/measured, latency in light
  scenes and 24/30 fps video (confirming `StartedFrame` does not defer sparse video), and switching
  frequency.
- 6002 with real panfrost implicit fences (Mesa GL/Vulkan clients, Waydroid/minigbm buffers,
  including Waydroid sync/desync subsurfaces): shell frame rate next to a GPU-heavy client and
  frequency of the 100 ms limit.
- 6003: whether clients use AFBC on panfrost, that clients select 16x16 AFBC, and effect on
  transaction elimination / bandwidth.
- Mode-H regression pass (qtmir video branch changes active in both modes): Waydroid video and
  cropped layers with `wp_viewport` (`QTMIR_VIEWPORT_SOURCE=0` fallback), protected video on H with
  and without `lomiri-system-compositor`'s overlay switch, and shell frame time in H (`take()` and
  `passBelowCanPlace()` per frame).

## Owner decisions / parity gaps
- Push `mir2-packaging` `t70pro-kms-integration` (`9b0b636dbc10716b259455c35fe9157fc17b0db6`) and
  `qtmir` `t70pro-kms-integration` (`27f745d3a36de00ed25e48cead6fa695d1c1002c`) to the forks, and
  update both pins in `host/build-debs.sh` in one commit.
- Parity gap (6001 on `mir:atomic-kms`): `6001` currently applies only to `mir:gbm-kms`;
  `atomic_kms_output.cpp` commits synchronously without `DRM_MODE_ATOMIC_NONBLOCK`, so mode K
  cannot have both L1 planes (`mir:atomic-kms`) and deferred flip waits (`6001`) until a follow-up
  adds non-blocking atomic page flips (`NONBLOCK` + `PAGE_FLIP_EVENT` via `KMSPageFlipper`) gated
  by `FlipWait`.
- New switches are off by default; decide whether/where `gfx-mode-kms.env` enables them after
  tablet measurement.

## Left on the builder / cleaned
- Kept: `~/src/wt/mir2-integration` (`9b0b636`), `~/src/wt/qtmir-integration` (`27f745d3`),
  `~/scratch/l1-build/build-debs.sh`, `~/scratch/l1-build/debs` (8.2 MB, `+t70pro12` packages),
  `/home/builder/logs/l1-debs.log`.
- Cleaned: `~/scratch/l1-build/{vm,root,dev,tmp,fence,tools}` (~11.8 GB freed), Mac `vm-state`,
  and unreachable loose objects in `~/src/wt/qtmir-integration`.
