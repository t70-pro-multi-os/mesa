# kernel-modules: MediaTek 모듈 저장소 통합 기록

작성 2026-12-02 저녁. 태블릿은 만지지 않았습니다. 푸시·fetch 없음. 공유 체크아웃(`~/ubuntu-touch-t70pro/kleaf/*`)의 HEAD·작업 트리와 `kleaf/out` 에는 쓰지 않았습니다(읽기만: `bazel-bin/.../modules_prepare_outdir.tar.gz`, `out/dist` 의 `.config`·`System.map`·`.ko`).

이번 시작 때 확인: `~/src/wt/kdm-integration`·`t70pro-integration` 가지·이 노트는 없었음(앞선 시도가 이 키로 남긴 것 없음) → 새로 만듦.

## 1. 가지와 커밋

저장소: `~/ubuntu-touch-t70pro/kleaf/kernel_device_modules-6.12` (원격 `gitea` = 비공개 Gitea `t70pro-kernel_device_modules-6.12`)

### `t70pro-integration` (작업 트리 `/home/builder/src/wt/kdm-integration`, 기준 `efad6df` = `gitea/t70pro`) — 검수 뒤 다시 만든 최종판

검수 고침 단계(11절)에서 가지를 다시 만들었습니다. 지금 끝은 **`8d290059d3e068b7dc840c5fc8827d8f2be55070`** (트리 `1dc5cf93fd4d`). 처음 판(병합 `2135f72` … 끝 `6a4e443`)은 버렸고 reflog 에만 남습니다.

첫 부모 줄:

| 커밋 | 내용 |
|---|---|
| `27e5317bfcf41c26f33c9ebe59e4764e7e485c36` | 보안 영상 묶음 병합(`--no-ff`, 둘째 부모 `2e7cbdb`). 설명은 검수가 준 문장대로(두 모드 공통 부분과 배치 정보 없을 때만인 부분을 나눔) |
| `f0d2200aaf10271062455b99a9206a96d26f00ca` | `mtk_disp_sec` ↔ `mediatek_drm_v1` 구조체 배치를 빌드 때 검사(KD-03; 머리 파일 설명 고침) |
| `ba075959b01b20c047e0858effd56be6114e0c68` | 사설 ioctl 4개를 DRM 마스터 전용으로 하는 모듈 변수 `display_ioctls_master_only`(KD-04, 기본 끔) |
| `96a7c44a99d4c81411b5f48aab1606556122b596` | SE 지원 없으면 SE ioctl 3개 `-EOPNOTSUPP`, 목록 머리 정적 초기화, `se_lock` `DEFINE_MUTEX` |
| `8d290059d3e068b7dc840c5fc8827d8f2be55070` | `MTK_MAP_DMA_BUF`/`UNMAP` 목록에 잠금(앞 판 `6a4e443` 과 같은 내용 + checkpatch 두 곳) |

병합 안의 19개(둘째 부모 줄, `efad6df` 위): 원격 `gitea/t70pro-kms-secure` 의 18개를 내용 그대로 다시 얹고 설명에서 기록성 문장만 뺀 것 + 주석만 고친 `2e7cbdb`. 18개를 얹은 끝 `c887f28` 의 트리가 앞 판 병합 `2135f72` 의 트리(`4096089e`)와 **똑같음**(`git diff --quiet` 확인).

옛 → 새 해시(원격 가지 `t70pro-kms-secure` 는 손대지 않음, 옛 해시는 거기 그대로 있음):

| 옛(원격) | 새(로컬) | 제목 |
|---|---|---|
| `5548bfb` | `4664aba` | generic KMS clients PRIME-import secure video buffers |
| `323271c` | `2ffa5d5` | planes report their stacking order (immutable zpos) |
| `4f1b2bc` | `343ec0e` | reserve bandwidth for every plane a generic client shows |
| `4300e23` | `c1efc74` | secure PRIME import falls back, and checks the size |
| `82f1b71` | `90130b2` | no CPU view of a secure GEM object |
| `9b8ff16` | `59a0435` | generic KMS secure mode follows all planes, and DPMS |
| `a6467d4` | `29f527d` | COLOR_ENCODING/COLOR_RANGE and readable formats |
| `760ac4f` | `3d1d598` | generic KMS shows protected video only on the panel |
| `bda3453` | `b528ce0` | secure-layer state in the DRM debugfs "state" file |
| `e2f8d29` | `0d524ee` | no kernel log line per secure layer for generic KMS |
| `dbd81d1` | `de282bc` | MTK_SEC_HND_TO_GEM_HND for generic KMS, and its error paths |
| `e9288ae` | `a8684ab` | generic KMS restore leaves secure layers to the secure thread |
| `5e1e54f` | `a5f9a1a` | generic KMS shows protected video with no other CRTC on |
| `46c9d40` | `67a297c` | comment: no implicit fences for secure imports |
| `a2638d1` | `241dfe2` | protected video alone: "on" is enabled, not only active |
| `e6ec722` | `c3a1567` | secure PRIME import asks disp_mtee_cb, not disp_sec_cb |
| `091076f` | `e258eb5` | MTK_SEC_HND_TO_GEM_HND for generic KMS takes the buffer once |
| `29ce53f` | `c887f28` | a generic KMS client cannot mark a buffer secure by modifier |
| `3c75335`(병합) | 없음 | 원격 가지의 `t70pro` 병합은 다시 만들 필요 없음(`efad6df` 가 `b99fd38` 를 이미 품음) |
| 앞 판 `63355a0` | `f0d2200` | 배치 검사 |
| 앞 판 `868b50e` | `ba07595` | KD-04(방식 바뀜) |
| 앞 판 `6a4e443` | `8d29005` | 목록 잠금 |

설명 안의 상호 참조 해시(예: "since 9b8ff16", "(5548bfb)")는 새 해시로 바꿨음. 저자·저자 날짜는 원래 것, 커미터는 lexia lim. 지문 줄은 원래 것을 그대로(5548bfb·323271c·4f1b2bc 는 "Claude Opus 5.5", 나머지 "Claude Fable 5.2"). 검수 고침 단계에서 새로 쓰거나 고친 커밋(`2e7cbdb`, `27e5317`, `96a7c44` 는 Opus 5.5 줄만; `f0d2200`, `ba07595` 는 Fable 줄 뒤에 Opus 5.5 줄) — 이 단계는 Opus 5.5 로 돌았기 때문(작업 지시는 Fable 5.2 줄을 요구했으나 실제 모델과 다르게 적지 않음).

포트 저장소(`~/ubuntu-touch-t70pro`)의 추적 파일에는 옛 해시가 하나도 없음(`git grep` 확인) → 끊기는 기록은 스크래치패드 노트(HANDOVER 등)뿐이고 위 표로 잇습니다.

### `t70pro-gpu-dram-draft` (작업 트리 `/home/builder/src/wt/kdm-gpu-dram-draft`, 기준 `efad6df`) — 초안, 통합 가지에 넣지 않음

| 커밋 | 내용 |
|---|---|
| `108911a009172b2d9c02b0d310b18245ce783b04` | `mt6789.dts`: panfrost GPU 노드에 `interconnects = <&dvfsrc MT6873_MASTER_GPUSYS &dvfsrc MT6873_SLAVE_DDR_EMI>` 와 점마다 `opp-peak-kBps` |

`t70pro-integration` 과 충돌 없이 합쳐짐(`git merge-tree`). 따로 둔 까닭: DT 요청은 끄고 켤 스위치가 없음(이미지에 들어가면 늘 켜짐). 계획(PLAN K-03)은 첫 회차에서 포트 스위치(`/sys/class/devfreq/mtk-dvfsrc-devfreq/userspace/set_freq`, 기본 끔)로 효과를 잰 뒤 DT 로 갈지 정하게 되어 있음.

## 2. 두 번째 검수 (KD-02): `t70pro-kms-secure` 전체 + 늦게 들어온 3커밋

읽은 것: `git diff b99fd38 3c75335`(가지 전체 순변경, 1345줄)과 화면 넘김 쪽 `git diff 7a0cb7a b99fd38`, 그리고 병합 트리에서 `mtk_atomic_commit`·`mtk_atomic_complete`·`mtk_atomic_check_plane_sec_state`·`mtk_drm_crtc_suspend`·`mtk_crtc_disable_secure_state`·`__mtk_crtc_restore_plane_setting`·`_ddp_cmdq_cb`·`mtk_crtc_kms_frame_latched`·`mtk_drm_gem_free_object`·`mtk_drm_mode_fb_create`·`mtk_plane_reset/duplicate_state/prepare_fb/atomic_update`·`mtk_sec_heap_main.c` 의 `is_support_secure_handle()`/`is_region_base_dmabuf()`/`dmabuf_to_sec_id()`.

결론: 보안 가지 커밋에서 새 결함은 찾지 못함. 확인한 것:
- 잠금: `mtk_atomic_commit` 은 nonblock 이어도 `mtk_atomic_complete` 를 ioctl 문맥에서 바로 부르고(commit.lock·CRTC 잠금·DRM 모드셋 잠금 유지), 그래서 `mtk_atomic_crtc_shows_secure()` 가 커밋에 없는 평면의 `plane->state` 를 읽어도 안전. 검사 단계의 `mtk_atomic_check_secure_alone()` 은 다른 CRTC 를 `drm_modeset_lock()` 으로 잠근 뒤 읽음 — 평면 상태를 바꾸려면 그 평면의 CRTC 상태(=잠금)를 가져와야 하므로(`drm_atomic_get_plane_state`) 충분. `-EDEADLK` 는 위로 올림.
- 보안 GCE 완료 콜백은 cmdq-sec 작업 큐에서 오고 `MTK_DRM_ASYNC_HANDLE` 이 켜져 있어(`mtk_drm_drv.h:38`) `ddp_cmdq_cb` 는 스핀락만 잡고 kthread 로 넘김 → 커밋이 `mtk_crtc_disable_secure_state()` 에서 보안 스레드에 동기 flush 해도 교착 없음.
- 수명: 보안 GEM 객체는 `sec_dma_buf` 참조로 dma-buf 를 쥐고 `mtk_drm_gem_free_object` 에서 놓음. 코어의 `obj->dma_buf` 참조는 마지막 핸들이 닫힐 때 코어가 놓음. `mtk_gem_prime_import_secure()` 실패 길(객체 put → free_object 가 sec_dma_buf put)·`MTK_SEC_HND_TO_GEM_HND` 의 세 실패 길(핸들 생성 실패, prime 표 추가 실패, 보안 핸들 없음) 모두 참조 균형 맞음. `base.resv` 를 dma-buf 것으로 두고 `drm_gem_private_object_init()` 가 덮어쓰지 않음, `PAGE_ALIGNED` 검사가 그 함수의 `BUG_ON` 을 막음.
- `is_support_secure_handle()` 은 `dmabuf->ops == &sec_buf_region_ops` 로만 판정 → panfrost·udmabuf 등 남의 dma-buf 를 PRIME 가져올 때도 안전.
- `mtk_fb_get_gem_obj()` 는 `fb->obj[]` 가 아니라 `mtk_fb->gem_obj` 를 봄 → 보안 fb 의 `obj[]` 를 비운 것(`82f1b71`)이 보안 판정을 깨지 않음. GETFB2 는 `create_handle` 로 가서 `-EACCES`.
- 프레임버퍼 크기 검사의 32비트 계산은 DRM 코어 `framebuffer_check()`(`height*pitch+offset <= UINT_MAX`, `pitch >= width*cpp`)가 먼저 막아 넘치지 않음.
- 화면 넘김(`b99fd38`)과의 맞물림: 보안 프레임의 완료도 같은 `ddp_cmdq_cb` → `mtk_crtc_kms_frame_latched()` 를 탐. 문제 없음(이벤트가 작업 큐 지연만큼 늦음 — 실기 몫).

찾아서 고친 원래 결함: `MTK_MAP_DMA_BUF`/`MTK_UNMAP_DMA_BUF` 가 전역 `dma_map_list` 를 잠금 없이 고침(DRM ioctl 은 잠금 없이 동시에 돎) → `6a4e443`.

찾았지만 고치지 않은 것(기기·결정 필요):
- KD-05: ESD 복구·DSI 모드 전환 뒤 보안 층은 평면 0 이 든 다음 커밋까지 꺼짐. 일반 클라이언트는 UI 평면만 넘기므로 멈춘 영상이면 계속 검정. 이 패널에서 ESD 검사가 도는지부터 기기에서 봐야 함(`dmesg | grep -i esd`). Mir 쪽 대책은 kernel-overlay-followups 9절(화면 커밋에 영상 평면 FB_ID 를 같이 싣기).
- `MTK_MAP_DMA_BUF` 는 6.12 의 `dma_buf_map_attachment()` 를 resv 잠금 없이 부름(lockdep 단언만 걸림, 원래 코드). 매핑은 파일을 닫아도 정리되지 않음(원래 코드). 마스터 전용으로 막았으므로 K 에서는 길이 닫힘.
- `mtk_disp_sec` 의 두 어긋난 접근(아래 3절)은 순정부터. 고치려면 `mtk_disp_sec` 를 v1 머리 파일로 빌드해야 하고 그러면 H 의 `gce_obj.base` 쓰기가 실제 자리로 가서 H 동작이 바뀜 — 실기 없이 안 함(KD-03 지시대로 지키기만).
- 사설 ioctl 가운데 플래그 0(인증도 필요 없음)인 것들(`MTK_KICK_IDLE`, `MTK_HWVSYNC_ON`, `MTK_DUMMY_CMD_ON`, `MTK_ESD_STAT_CHK`, `MTK_PQ_PROXY_IOCTL`, `MTK_PQ_FRAME_CONFIG`, `MTK_SET_CHIST_CONFIG`, `MTK_MML_CTRL`, `MTK_DEBUG_LOG`, `MTK_DRM_SET_LEASE_INFO` 등)은 그대로 둠. K 에서도 컨테이너의 화질 서비스(PQ)가 마스터가 아닌 채로 PQ ioctl 을 쓸 수 있어, 막으면 그것이 깨짐. 막을지는 PQ 서비스가 K 에서 실제로 무엇을 부르는지 본 뒤.
- checkpatch: 새 머리 파일의 매크로에 "Macros with multiple statements should be enclosed in a do - while loop"(파일 범위 static_assert 묶음이라 do-while 불가, 거짓 경보), `63355a0` 설명 한 줄이 75자 초과(77자). 서명 줄 형식 경고는 저장소 관례.

## 3. KD-03 빌드 때 구조체 검사 (지금 `f0d2200`, 앞 판 `63355a0`)

- 새 머리 파일 `include/soc/mediatek/mtk_disp_sec_layout.h`(kdm 최상위 `:headers` ddk_headers 의 `linux_includes = ["include"]` 로 모든 DDK 모듈에 보임 — `define_mgk_ddk_ko` 가 늘 `//kernel_device_modules-6.12:headers` 에 기댐, `build/bazel_mgk_rules/mgk_ddk_ko.bzl:58-59,88-89`). `include/` 아래에는 BUILD 파일이 없어 루트 패키지 glob 에 듦.
- 두 모듈이 각자 자기 머리 파일로 `MTK_DISP_SEC_LAYOUT_CHECK()` 를 파일 범위 `static_assert` 로 검사: CRTC `base`(0), `gce_obj`(2248, 잠금 디버그 없는 빌드에서만), `gce_obj` 안의 `client[CLIENT_SEC_CFG]`(56), `CLIENT_SEC_CFG`(7), comp `dev`/`mtk_crtc`/`id`/`fb`(56/64/92/104), priv `drm`(0), gem `base`(0)과 `drm_gem_object` 뒤 `dma_addr`/`sec`/`sec_id`/`sec_dma_buf`(16/48/52/56), `DISP_SEC_*` 0~6.
- 어긋난 두 접근 고정: D2 는 `gce_obj.base`(gce_obj 안 264)·`priv->data`(16744, 잠금 디버그 없는 빌드), v1 은 그 자리가 `gce_obj.event[EVENT_SYNC_TOKEN_VIDLE_POWER_ON]`(+다음 칸)·`unreference.work.func` 인지.
- 측정값(병합 트리, 이 빌드 구성): 
  - v1: crtc.gce_obj 2248, client[7] 2304, gce_obj.base 2408, event[24] 2512, comp dev56 mtk_crtc64 id92 fb104, priv.data 16616, unreference.work.func 16744, gem dma_addr384 sec416 sec_id420 sec_dma_buf424, sizeof(drm_gem_object) 368, sizeof crtc 19432/priv 19056/comp 1400
  - D2: crtc.gce_obj 2248, client[7] 2304, gce_obj.base 2512, comp 같음, priv.data 16744, gem 같음, sizeof crtc 20120/priv 21416/comp 320
  - 스크립트: `<scratchpad>/integration/kernel-modules-tools/layout.sh`, `layout_probe.c` (`<scratchpad>` = 이 문서를 쓴 맥 세션(`cbb5138b-3f05-4c76-9992-ee878d055518`)의 임시 작업 폴더(`/private/tmp/claude-501/` 아래). 재부팅이나 정리 때 지워질 수 있습니다.)
- 확인: 두 모듈 오브젝트 컴파일 통과. 거꾸로 시험(`neg.sh`) 넷 모두 빌드가 멈춤: v1 `gce_obj` 앞에 칸, v1 `unreference` 앞에 칸, D2 gem `sec` 앞에 칸, D2 `DISP_SEC_*` 사이에 값 추가. `-DCONFIG_DEBUG_MUTEXES=1` 로 흉내 내도 v1 이 빌드됨(절대 오프셋 검사가 꺼지고 상대 검사는 그대로). 더 큰 잠금 디버그 흉내(`LOCKDEP`·`DEBUG_SPINLOCK` 등)는 커널 자체 `mm_types.h` 단언이 먼저 깨져 흉내로 볼 수 없었음.
- 검수 고침에서 머리 파일 설명을 고침: `event[24..25]` 를 쓰는 곳은 pre-TE 이벤트 고리와 트리거 고리의 pre-TE 갈래뿐이고, 옵션 넷(`PREFETCH_TE`, `VIDLE_APSRC_OFF`, `VIDLE_DSI_PLL_OFF`, `CHECK_TRIGGER_MERGE`)이 조건. 기기 없이 확인함: `mtk_drm_helper.c` 의 해석은 DT `helper-name` 에 이름이 없으면 값 0(표 기본값도 넷 다 0, 92-95행), `mt6789.dts` 의 `helper-name` 목록에 넷 다 없음(그 이름을 쓰는 DT 는 MT8678 dtsi 둘뿐), 코드에서 넷을 켜는 곳은 `mtk_debug.c:3056` 의 디버그 명령(옵션 이름=값)뿐. 쓰는 곳: `mtk_crtc_start_event_loop()`(넷 다 꺼지면 바로 돌아감, 11758행), 트리거 고리 12477-12499행(`pre_te_cfg` 값은 12406-12420행에서 옵션이 꺼지면 false).
- 처음 판(로컬 `146135f`)은 절대 오프셋만 써서 eng 구성(`kernel/configs/eng.config` 에 `PROVE_LOCKING=y`)이면 빌드가 깨졌을 것 → 원격에 없는 제 로컬 커밋이라 다시 만들었음(`63355a0`). 나중 두 커밋도 그 위로 다시 얹음(내용 같음).

## 4. KD-04 사설 ioctl 마스터 전용 (지금 `ba07595`, 앞 판 `868b50e`)

- 지금 판: 모듈 변수 `display_ioctls_master_only`(bool, 0644, 기본 N). Y 이면 `MTK_SET_DDP_MODE`, `MTK_SET_OVL_LAYER`, `MTK_MAP_DMA_BUF`, `MTK_UNMAP_DMA_BUF` 는 `drm_is_current_master()` 가 아닌 파일에 `-EACCES`. N 이면 ioctl 표의 플래그(DRM_AUTH)대로 — H 는 KD-04 이전과 똑같음(부팅 순서·여는 파일과 무관).
- 앞 판(`868b50e`)은 `!hwc_layering_seen` 에 기대 막았음. 검수 지적: H 에서도 HWC 의 첫 배치 정보 전에 `DrmDevice::activateDisplay`(hwcomposer.mtk_common.so 0x171534, ioctl 0xC0046449)가 `MTK_SET_DDP_MODE` 를 부르고, 그 fd 가 마스터가 아니면(리눅스 쪽이 card0 을 먼저 열었거나 다른 fd) H 가 깨짐 → 방식 2(포트가 고르는 명시적 모드)로 바꿈. 방식 1(일반 커밋을 본 뒤 잠그는 걸쇠)은 H 의 첫 커밋에 LYE_IDX 가 없을 가능성을 배제 못 해 택하지 않음.
- **포트가 해야 할 일(이 저장소 밖, 하지 않음)**: K(`gfx-mode kms`)에서 Mir(lightdm) 시작 전에 `echo Y > /sys/module/mediatek_drm_v1/parameters/display_ioctls_master_only`. 자리는 `/usr/share/t70pro/gfx-kms/lightdm.service.conf` 의 `ExecStartPre`(`wait-drm` 뒤: 그때 모듈이 올라와 있음) 또는 `t70pro-gpu-panfrost.service`. `mediatek_drm_v1` 는 1단계 목록(`vendor-ramdisk-overlay/lib/modules/modules.load` 81행)이라 적재 때 옵션을 줄 수 없음 → 실행 중 쓰기용으로 0644. 포트가 이것을 안 하면 K 에서도 막지 않음(KD-04 이전과 같음, 안전한 기본값).
- 이 드라이버는 `DRIVER_RENDER` 가 없어 렌더 노드가 없음 → 대상은 기본 노드의 인증된 클라이언트.
- H 위험(실기 확인 필요): H 부팅에서 HWC 가 첫 배치 정보 전에 `MTK_SET_DDP_MODE` 를 부르고, 그때 HWC 가 DRM 마스터가 아니면 `-EACCES`. HWC 는 원자적 커밋을 하므로 마스터여야 정상이고(DRM 은 첫 여는 쪽을 마스터로), 그래서 문제없다고 판단. HWC 라이브러리에 `DRM_IOCTL_MTK_SET_DDP_MODE err:%d` 기록 문자열이 있음(`blob/index/meta.json` 16234) → H 부팅 logcat 에서 이 줄에 `-13` 이 없는지 볼 것.
- K: Mir 는 이 ioctl 들을 쓰지 않음. 컨테이너의 다른 서비스가 K 에서 `MTK_MAP_DMA_BUF` 등을 부르면 거절됨(지금 알려진 사용자 없음; HWC 문자열 목록에도 MAP/SET_OVL_LAYER 없음).

## 5. 커널 설정 (영상 경로, VD-04 등)

변경 없음 — 그래서 `~/src/wt/kernel-config-video` 가지는 만들지 않았습니다.
- `CONFIG_UDMABUF=y`: `kernel-6.12/arch/arm64/configs/gki_defconfig:599`(그리고 `t70pro_defconfig:5761`). 마지막 빌드의 `.config`(`out/dist/kernel_device_modules-6.12/mgk_64_k612.user/.config:5873`, `t70pro-halium.config` 항목 `DRM_PANFROST=m`·`STATIC_USERMODEHELPER_PATH` 가 같이 든 것)에 `=y`, `System.map` 에 `udmabuf_ioctl`·`udmabuf_create` 등 13개 기호 → Image 에 들어 있음. 의존 `MEMFD_CREATE=y`, `DMA_SHARED_BUFFER=y`.
- 그 밖에 영상 경로가 쓰는 것도 모두 켜져 있음: `MEDIA_CONTROLLER=y`, `V4L2_MEM2MEM_DEV=y`, `VIDEOBUF2_DMA_CONTIG/SG=y`, `SYNC_FILE=y`, `DMABUF_HEAPS=y`(+ MTK `DEVICE_MODULES_DMABUF_HEAPS_SYSTEM=m`). MTK 디코더(`mtk-vcodec`)는 요청 API 를 쓰지 않는 상태 유지형(VCU)이라 `MEDIA_CONTROLLER_REQUEST_API` 불필요(드라이버 소스에 `media_request`·`REQUEST_API` 없음).
- VD-03 의 모듈 쪽: `MTK_TRUSTED_MEMORY_SUBSYSTEM=m`, `MTK_GZ_*=m`, `MTK_CMDQ_MBOX_EXT=m`, `VIDEO_MEDIATEK_VCU=m`, `VIDEO_MEDIATEK_VCODEC_V1/V2=y`, `MTK_MDP_MT6789=m`, `MTK_WIDEVINE_DRM=m` 모두 빌드됨. 포트 `modules/vendor_dlkm.modules.load` 75-93·140·162-163행에 다 있고 `panfrost.vendor_dlkm.exclude` 는 이 가운데 `mtk-vcodec-sys-api.ko` 만 뺌(디코더·인코더는 그것 없이 돎).
- 남는 것은 udev 권한(`/dev/udmabuf` 0666, 포트 규칙) — 포트 쪽, 이 저장소 아님. 빌더 VM 에서는 OrbStack 이 udmabuf 열기를 막아 시험 못 함(media-hub 노트와 같음).

## 6. GPU 플랫폼 항목

### DRAM 단계(K-03 장치 나무 초안) — `108911a` (초안 가지)
- 제공자: `mtk-emi.ko`(`CONFIG_INTERCONNECT_MTK_EMI=m`, `drivers/interconnect/mediatek/mtk-emi.c`, `mediatek,mt6789-dvfsrc` → `mt6873_icc`), 1단계 목록(`vendor-ramdisk-overlay/lib/modules/modules.load` 45행)이라 panfrost(나중에 `gpu-panfrost` 가 올림)보다 먼저 있음. cm_mgr·fpsgo 가 같은 `<&dvfsrc MT6873_MASTER_MCUSYS ...>` 를 씀. GPUSYS 노드는 `SLAVE_DDR_EMI` 로 이어지고 peak 은 최대값으로 모여 `DVFSRC_SW_PEAK_BW`(100 MB/s 단위)로.
- 커널: OPP 코어가 `interconnects` 가 있으면 `dev_pm_opp_of_find_icc_paths()`(probe 때, 제공자가 없으면 `-EPROBE_DEFER`)·`_set_opp_bw()`(`dev_pm_opp_set_opp()` 마다). panfrost 의 MT6789 target 이 `dev_pm_opp_set_opp()` 를 부름(`panfrost_mt6789.c:629`). 드라이버 코드 필요 없음. 모든 OPP 에 속성이 있어야 함(없으면 `_set_opp_bw` 가 NULL `bandwidth` 를 읽음) → 14점 모두 넣음.
- 값(근거 없는 부분은 "규칙"): 클록에 비례, 921 MHz = dvfsrc 최고 단계 10.2 GB/s, 위로 올림해 dvfsrc 단계(2.5/3.8/5.1/5.9/7.6/10.2 GB/s)에 맞춤, 390 MHz = 0. 결과: 390→0, 467→5.9, 545·622→7.6, 700 이상→10.2 GB/s. 블롭은 고정 표가 아니라 SSPM 펌웨어의 예측기(`gpu_bm.c`, mtk_gpu_qos)라 옮길 표가 없음.
- 주의(소유자·회차 판단):
  - K-01(하한=상한, 포트 `gpu-floor`)과 같이 있으면 GPU 가 화면 켜진 동안 늘 921 MHz → DRAM 최고 단계가 늘 요청됨 = 포트 스위치 K-03(가) "화면 켜진 동안 DRAM 최고" 와 같은 효과.
  - MT6789 의 panfrost 호환 자료에 `GPU_PM_VREG_OFF` 가 없어(`panfrost_drv.c:773`, `RT | SUPPLIES_FIRST` 뿐) OPP 를 지우는 곳이 없음 → 런타임 절전 중에도, 시스템 절전 중에도 마지막 점의 요청이 남음. `gpu-floor` 가 화면 꺼짐에 하한을 푸는지, devfreq 가 390 MHz 로 내려가는지에 따라 화면 꺼짐 대기 전력이 갈림. SPM 이 절전 중 DVFSRC SW 요청을 무시하는지는 기기에서만 앎.
- 확인: cpp(clang) + 빌드 출력의 `scripts/dtc/dtc` 로 `mt6789.dts` 를 dtb 로 만들고 되풀어 `efad6df` 판과 비교 → 차이는 `interconnects` 한 줄과 14개 `opp-peak-kBps` 뿐(`dtc.sh`). Kleaf 의 DTB/DTBO 빌드는 안 함.

### 잡 기록기(TL-09)
- 출시 빌드에는 들어 있지 않음 → 할 일 없음. 근거: 기록기는 `vendor/mediatek/kernel_modules` 의 가지 `t70pro-kbase-capture`(`0b64833`·`3477783`·`1198b3d`, `gitea` 에도 있음)에만 있고, 공유 체크아웃은 `t70pro`(`b394c06`), 매니페스트 핀 `0d0f152` 에는 없음(`git grep JM_CAPTURE HEAD` 0건). 마지막 빌드의 `mali_kbase_mt6789_a16w_jm.ko` 에 `jm_capture` 기호 0개(`llvm-nm`).
- 위험: 그 가지는 `config/fragment/mt6789.fragment` 에 `CONFIG_MALI_MTK_JM_CAPTURE=y` 를 넣음 → 가지를 `t70pro` 로 합치면 출시 빌드에 켜짐. 합칠 때는 그 한 줄을 빼고(Kconfig 기본은 n) 기록 회차용 빌드에서만 켜야 함. 그 저장소는 이 작업의 소유가 아니라 손대지 않았음.

## 7. 확인한 방법 (기기 없이)

(검수 고침 단계의 재확인은 11절.)

- 컴파일: kleaf `modules_prepare_outdir.tar.gz` 를 `~/scratch/kdm-integration-cc` 에 풀고 kleaf clang(`clang-r536225`)·`BUILD.bazel` 의 copts 로 `make M=`(`kernel-modules-tools/cc.sh`, 앞선 `kernel-tools/cc.sh` 를 경로만 바꾼 것). 병합 트리에서 `mediatek_drm_v1` 소스 74개 `-Werror` 통과(경고 0) + `mtk_disp_sec.o` 통과. 그 뒤 바뀐 `mtk_drm_drv.o`·`mtk_disp_sec.o` 를 커밋마다 다시 컴파일. 링크·modpost·Kleaf 빌드는 안 함.
- 앞선 단위 시험 두 개(`k-video-l1-impl/kernel-tools/unit-checks.sh`, `unit-checks-import.sh`)를 `WT=~/src/wt/kdm-integration` 로 돌려 모두 PASS(색 행렬, 형식 거절, "보호 영상은 혼자" 288가지, 가져오기 13묶음).
- 풀어 둔 준비 트리(서명 키 `mtk_signing_key.pem` 포함)와 기록(`~/logs/kdm-integration-cc-*.log`)은 확인 뒤 지웠음. 빌더에 남긴 것은 작업 트리 둘(원격에 없으니 지우면 안 됨)뿐.

## 8. 전체 빌드가 확인해야 하는 것

1. `t70pro-integration`(`8d29005`)으로 Kleaf 전체 빌드: `mediatek_drm_v1.ko`(1단계 목록)와 `mtk_disp_sec.ko`(vendor_dlkm 162행)를 **같은 빌드에서** 만들어 둘 다 교체(HANDOVER O-10). 링크·modpost 처음.
2. DDK 샌드박스에서 `<soc/mediatek/mtk_disp_sec_layout.h>` 가 두 모듈에 보이는지(최상위 `:headers` 경유), `static_assert` 들이 Bazel 빌드 구성에서도 통과하는지(값은 이 `.user` 구성 기준).
3. 새 외부 기호 없음: `mediatek_drm_v1` 는 `drm_is_current_master`(이미 쓰던 것)만, `mtk_disp_sec` 는 `is_support_secure_handle`(앞선 커밋부터) — modpost 로 확인. 모듈 변수는 `modinfo mediatek_drm_v1.ko` 에 `parm: display_ioctls_master_only:...(bool)` 로 보여야 함.
4. 모듈 vermagic·서명이 이미지의 Image 와 맞는지.
5. 초안을 합친다면: Kleaf DTB/DTBO 빌드가 받아들이는지, dt 검사 경고 없는지, 그리고 `mtk-emi.ko` 가 K 모듈 묶음의 1단계 목록(`vendor-ramdisk-overlay/lib/modules/modules.load` 43-45행: `mtk-dvfsrc`, `mtk-dvfsrc-regulator`, `mtk-emi`; `modules/panfrost.*` 의 빼기 목록에는 셋 다 없음)에 남아 있는지 — `interconnects` 가 생기면 panfrost 의 OPP 표 할당(`panfrost_mt6789` 의 `devm_pm_opp_set_config`)이 ICC 경로를 찾고 제공자가 없으면 `-EPROBE_DEFER` 로 멈춤.
6. 매니페스트 핀(`lexia/t70pro-kleaf-manifest`): 지금 핀 `0fc8f92` → 푸시 뒤 `t70pro` 끝.

## 9. 태블릿에서만 알 수 있는 것

- H 회귀: HWC logcat 에 `DRM_IOCTL_MTK_SET_DDP_MODE err:-13` 없음(모듈 변수 기본 N 이라 생기면 안 됨, 확인용), 화면·L1 재생 그대로, debugfs `state` 의 `generic-kms=0`, `cat /sys/module/mediatek_drm_v1/parameters/display_ioctls_master_only` 가 N.
- K: 보안 가져오기·평면 경로 전부(HANDOVER 5절 2부 그대로). 포트가 변수를 Y 로 둔 뒤 Mir·컨테이너 서비스가 막힌 ioctl 에서 `-EACCES` 를 받지 않는지(`dmesg`/Mir 기록에 `Permission denied` 없음).
- KD-05: `dmesg | grep -i esd` 로 이 패널의 ESD 검사 여부.
- DRAM 초안(합친다면): panfrost 가 `-EPROBE_DEFER` 에 머물지 않고 뜨는지(`dmesg`, `/sys/class/devfreq/13000000.gpu` 있음); K 부하 중 `/sys/class/devfreq/mtk-dvfsrc-devfreq/cur_freq`·`trans_stat`, 화면 꺼짐·절전 중 대기 전류, PLAN 비교 2(`--ddr-top` 있이·없이)와 같은 결과인지.
- `event[24..25]` 덮어쓰기: 옵션 넷이 꺼져 있음은 기기 없이 확인됨(3절). 기기 쪽 남은 것은 디버그 명령으로 넷 가운데 하나를 실행 중에 켜는 경우뿐(그때는 v1 의 그 두 이벤트 번호가 `mtk_disp_sec` 가 쓴 포인터 값이 됨 — 순정부터 같음).

## 10. 소유자 결정

- 푸시: `t70pro-integration`(`8d29005`) → Gitea `t70pro`(빨리 감기: `efad6df` 자손). 보안 영상 18개는 원격 `t70pro-kms-secure` 와 내용은 같고 해시가 다름(설명에서 기록성 문장 뺌) → `t70pro` 에는 새 해시로 들어가고, 원격 `t70pro-kms-secure`(옛 설명 그대로)는 남음. 그 원격 가지를 지울지·보관할지(기록성 글 조사·force-push 결정과 함께). 그 뒤 매니페스트 핀, 그 뒤 `~/src/wt/kdm-kms-secure` 정리(그 전엔 지우면 안 됨).
- 포트: K 에서 `display_ioctls_master_only=Y` 를 쓰는 한 줄(4절) — 포트 작업 몫.
- DRAM 초안(`t70pro-gpu-dram-draft`)을 첫 회차 숫자 뒤에 합칠지, 값(비례·올림 규칙)을 그대로 둘지. 합치면 끌 스위치가 없음.
- 잡 기록기 가지를 합칠 때 `mt6789.fragment` 의 `=y` 처리.
- 플래그 0 인 사설 ioctl 들을 K 에서도 막을지(PQ 서비스 확인 뒤). 막는다면 같은 모듈 변수에 묶는 것이 자연스러움.

## 11. 검수 고침 단계 (같은 날 밤)

검수 8건(주요 3, 사소 5)을 모두 반영. 시작 때 상태: 작업 트리 깨끗, 끝 `6a4e443`, 앞선 고침 시도 흔적 없음.

1. (주요) KD-04 가 부팅 순서에 기댐 → 모듈 변수 방식으로 다시 씀(`ba07595`, 4절). 앞 판 커밋에 접어 넣음(로컬·미푸시).
2. (주요) `dma_map_list` 머리가 `CONFIG_MTK_SE_SUPPORT` 일 때만 초기화(이 빌드 `.config:8817` 은 꺼짐) → 인증된 클라이언트 ioctl 하나로 NULL 역참조, `PANIC_ON_OOPS=y`(.config:8084)라 패닉; `LIST_HARDENED=y`(7502). 고침 `96a7c44`: SE 없으면 `MTK_SET_OVL_LAYER`·`MAP`·`UNMAP` 가 `-EOPNOTSUPP`, 머리 `LIST_HEAD_INIT` 정적 초기화(probe 의 조건부 memset/INIT 지움). 검수에 없던 같은 종류 결함도 함께: `se_lock` 은 어디서도 `mutex_init` 되지 않음(모든 구성) → `DEFINE_MUTEX`. H 의 HWC ioctl 이름 목록에 세 ioctl 은 없음(검수 확인). 순서는 잠금 커밋(`8d29005`) 앞.
3. (주요) 병합이 끌고 오는 원격 커밋 설명의 기록성 문장 → 가지를 다시 만듦(1절 표). 18개 cherry-pick, 설명에서 "Compile-checked … not tested on the device." 단락(13개), `a2638d1` 의 모의 288가지 단락, `5548bfb` 의 "needs a device read" 문장, `4f1b2bc` 의 경고 괄호를 지우고 나머지 그대로. 트리 동일 확인. 원격 가지는 그대로. 소유자 결정에 원격 가지 처리 남김.
4. (사소) 병합 설명 → 새 병합 `27e5317` 에 검수 문장(두 모드 공통 목록 + "the rest applies only while no HWC layering data has been seen"), 역사 단락 없음.
5. (사소) 역사형 주석 넷(mmp, gem, crtc suspend, note_sec_switch) → `2e7cbdb`(주석만, 묶음 안 마지막). 다섯째(`868b50e` 의 "as before")는 KD-04 다시 쓰며 없어짐.
6. (사소) `mtk_atomic_check_secure_alone()` 위 주석 → `ba07595` 에서 고침.
7. (사소) 배치 머리 파일 설명 → `f0d2200`, 3절. 태블릿 항목에서 옵션 확인을 "확인됨"으로 옮김.
8. (사소) DRAM 초안 보고 누락 → 8절 5번, 9절에 넣음.

다시 한 확인(빌더, 공유 트리 읽기만):
- `cc.sh prep` → `cc.sh v1`: 최종 트리(`cf5285e` = 공백 고치기 전, 차이는 `mtk_drm_drv.c` 공백 2줄) `mediatek_drm_v1` 소스 74개 `-Werror` 통과, 경고 0. `cc.sh sec`: `mtk_disp_sec.o` 통과. 공백 고친 뒤 `mtk_drm_drv.o` 다시 통과.
- `-DCONFIG_MTK_SE_SUPPORT=1` 로 `mtk_drm_drv.o`·`mtk_drm_crtc.o` 통과(SE 켠 구성에서도 새 코드가 빌드됨). `-DCONFIG_DEBUG_MUTEXES=1` 로 `mtk_drm_drv.o` 통과.
- `llvm-nm`: `__param_display_ioctls_master_only`, modinfo 문자열 `parmtype=display_ioctls_master_only:bool`.
- `layout.sh`: v1 `0 2248 2304 2408 7 56 92 104 64 0 16616 … 16744`, D2 `… 2512 … 16744 …` — 앞과 같음.
- `neg.sh`: 넷 모두 static_assert 로 멈춤(crtc-v1, priv-v1, gem-sec, enum-sec).
- `unit-checks.sh`(색 행렬·형식·보호 영상 혼자 288가지, 거절 172) PASS, `unit-checks-import.sh`(13묶음) PASS — `WT=~/src/wt/kdm-integration`, 끝 `cf5285e` 트리(공백 고치기 전; 두 시험이 잘라 쓰는 함수와 무관).
- checkpatch `--strict`: 새·고친 커밋 다섯에 `Co-Authored-By` 서명 형식 경고뿐, 배치 커밋의 do-while 오류(파일 범위 static_assert 묶음, 거짓 경보)와 MAINTAINERS 경고는 그대로. 잠금 커밋의 CHECK 둘(구조체 뒤 빈 줄, 괄호 맞춤)은 고쳐 접음.
- DRAM 초안 `108911a` 는 새 끝과도 `git merge-tree` 충돌 없음.
- 정리: `~/scratch/kdm-integration-cc`(서명 키 포함)와 `~/logs/kdm-fix-cc-*.log` 지움. 남긴 것: 작업 트리 둘. 공유 `.git/rr-cache` 에 잠금 커밋 충돌 해결 기록 하나가 생김(rerere, 무해).
- 메시지 파일: `kernel-modules-msgs/fix/`(새 설명), `kernel-modules-msgs/rebuild/`(원본·정리본·`map.txt`), 스크립트 `kernel-modules-tools/rebuild.sh`, `comments.py`, `master.py`, `se.py`.
