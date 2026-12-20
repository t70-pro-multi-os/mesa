# K 구성 영상·Widevine L1: 인계 문서

작성 2026-12-02 09:15. 기기는 만지지 않았습니다. 이 문서의 "컴파일", "단위 시험", "문법 검사", "실기 미확인"은 글자 그대로입니다. **실기에서 확인된 것은 하나도 없습니다.**

다섯 구성요소의 작업 트리를 다시 읽어 서로 맞물리는 곳(이름, 함수 꼴, 버퍼 주인, 형식·모디파이어, 평면)을 맞춰 보았고, 간단한 어긋남 다섯 건은 해당 작업 트리에 새 커밋으로 고쳤습니다(푸시·amend·force 없음). 구성요소별 자세한 기록은 같은 폴더의 `mir-kms-passthrough.md`, `qtmir-kms-video.md`, `secure-blit-service.md`, `media-hub-v4l2.md`, `kernel-overlay-followups.md` 입니다.

---

## 1. 한눈에: 지금 있는 것

빌더 = `orb -m builder -u builder`. 모든 작업 트리는 깨끗합니다(커밋 안 된 변경 없음).

| 구성요소 | 작업 트리(빌더) | 가지 | 끝 커밋 | 원격 | 확인 수준 |
|---|---|---|---|---|---|
| Mir 2.28 포장 | `/home/builder/src/wt/mir2-kms-l1` | `t70pro-kms-l1` | `3388e07053016cf37bfa378bf30358754c511c8f` | 푸시 안 함. 포크 `t70pro`(`00e16b0`)에 빨리 감기 가능 | `ddb7fd6` 까지: 꾸러미 빌드·단위 시험·가상 머신. 그 뒤 병합(`c515f4b`)과 4014(`3388e07`): 패치 열이 `393acd8` 에 붙는 것과 한 파일 문법 검사만 |
| qtmir | `/home/builder/src/wt/qtmir-kms-video` | `t70pro-kms-video` | `e2a69d568e2ab956080003a7b0a7019bcfa559f3` | 푸시 안 함. 포크 `t70pro`(`81ed5254`)에 빨리 감기 가능 | `1a71528f`: 세 조합 꾸러미 빌드·시험. 병합(`e2a69d56`)은 changelog 만 손댐, 다시 빌드 안 함 |
| secure-video-blit | `/home/builder/src/wt/secure-video-blit` | `main` | `5dc4abfa18cd6dbeb031ff62a8961aeb4c7d749c` (트리 `f1f413032bdb3ffc40199f4ddf35205394d23daa`) | **원격 없음**(지우면 안 됨) | 호스트 쪽 컴파일·시험 다섯 통과(빌더 호스트에서 다시 돌림). 안드로이드 쪽 Soong 빌드 안 함. 바인더 트랜잭션은 한 번도 실행 안 됨 |
| media-hub | `/home/builder/src/wt/media-hub-kms` | `t70pro-kms-video` | `09983520981a1003899eefc9675db0456d758b6d` | 포크 저장소가 아직 없음 | 꾸러미 빌드·자동 시험 |
| 포트(영상 디코더) | `/home/builder/src/wt/port-kms-video` | `kms-video` | `6befafdbb2018639407fd08cc7cedf15fa6e1e27` | 푸시 안 함 | 스크립트 시험. `halium-16.0`(`84d751e`)과 충돌 없이 합쳐짐(`git merge-tree` 확인) |
| 커널(`kernel_device_modules-6.12`) | `/home/builder/src/wt/kdm-kms-secure` | `t70pro-kms-secure` | `3c753353be98448d775b8a629af1a45b1182e324` (트리 `63a54fa911ebf38c2c250f77afb924211a661a12`) | `gitea/t70pro-kms-secure` 는 `29ce53f` 를 가리킴(아래 4절 O-9). 병합 커밋 `3c75335` 는 빌더에만 | 소스 74개 `-Werror` 컴파일(그 트리 `63a54fa`)·단위 시험. 링크·modpost·kleaf 빌드 안 함 |

꾸러미 판(이번에 바뀜): Mir `…gbpbb509f+t70pro11`, qtmir `…gbp325ac7+t70pro11`, secure-video-blit `0.1.0+t70pro3`, media-hub `…f5e8d38+ubports26.04.1+t70pro2`.

---

## 2. 맞물림 점검 결과

### 2.1 읽어서 맞는 것으로 확인한 것 (실행 아님)

| 맞물리는 곳 | 확인한 것 |
|---|---|
| Mir 변환기 인터페이스 ↔ secure-video-blit 모듈 | Mir 의 `include/platform/mir/graphics/protected_buffer_converter.h` 와 모듈의 사본 `mir/mir_protected_buffer_converter.h` 를 각각 넣어 컴파일한 프로그램으로 구조체 넷의 크기(72·120·96·40)와 칸 위치 20개, ABI 번호(2), 상수가 모두 같음을 확인. 진입점 이름 같음. fd 주인(원본은 호출 동안 Mir 것, 결과는 `release()` 까지 모듈 것), 펜스(Mir 가 닫음), `offsets[0] = 0`, 모디파이어 `DRM_FORMAT_MOD_INVALID` → Mir 가 모디파이어 없는 `drmModeAddFB2` 로(커널이 요구하는 꼴) |
| 회전·뒤집기 뜻 | qtmir(`mirsurfaceitem.cpp:912-922`: x축이 아래로 가면 90) → Mir `Placement`("시계 방향, 90 이면 원본의 폭이 아래로") → 변환기 요청(같은 문장) → 모듈(`SVB_TRANSFORM_ROT_90`, 뒤집기 먼저) → 서비스(안드로이드 변환 비트와 같은 뜻). 네 곳이 같은 약속 |
| qtmir 가 보는 Mir 머리 파일 | qtmir 가 컴파일된 판(`5f90ea3`)과 지금 끝의 `client_buffer_passthrough.h`, `external_image_texture.h` 가 글자까지 같음(두 판의 패치 열을 각각 붙여 `diff`) |
| Mir 평면 고르기 ↔ 커널 | 커널: CRTC 0 의 평면 0 = PRIMARY, 1…(끝-1) = OVERLAY, 끝 = CURSOR(`mtk_drm_crtc.c:22943-22947`), 모든 평면에 고정 `zpos`, `pixel blend mode`(None·Pre-multiplied·Coverage), 형식 목록에 `ARGB8888`. Mir `choose_underlay_layout()` 은 주평면 위 가장 가까운 OVERLAY 평면 = 평면 1 을 화면용으로 고름. 일반 클라이언트가 쓸 수 있는 평면(0·1)과 같음. 속성 이름 `zpos`, `pixel blend mode`/`Pre-multiplied`, `COLOR_ENCODING`/`ITU-R BT.601 YCbCr`·`ITU-R BT.709 YCbCr`, `COLOR_RANGE`/`YCbCr limited range`·`YCbCr full range`, `IN_FENCE_FD` 모두 커널이 만드는 이름과 같음 |
| 버퍼 수명 Mir ↔ 커널 | Mir 는 `drmPrimeFDToHandle` → `AddFB2` 뒤 GEM 핸들을 바로 닫음. 커널 프레임버퍼가 GEM 객체를 쥐고(`mtk_drm_fb.c:150,125`) 객체가 dma-buf 를 쥠(`sec_dma_buf`). 문제없음 |
| 변환 결과 형식 ↔ 커널 | 서비스가 내는 `XBGR8888`·`XRGB8888`·`YUYV` 는 모두 OVL 이 읽고(`ovl_fmt_convert()`), 커널의 형식 거절 목록(`a6467d4`)에 없음. 결과 힙 `mtk_svp_region-aligned` 는 Mir 의 이름 표(`mtk_svp_region` 앞머리)와 커널의 "보안 핸들이 있는 영역 힙" 둘 다에 듦 |
| 변환을 부르는 스레드(secure-video-blit 의 질문) | qtmir 는 `ThreadedOpenGL` 을 참으로 알리고(`src/platforms/mirserver/qpa/mirserverintegration.cpp:98`) 포트 오버레이에 `QSG_RENDER_LOOP` 설정이 없음 → Lomiri 는 스레드 렌더 루프, `swapBuffers`→`place_below`→`convert()` 는 **렌더 스레드**. 모듈이 서비스 조회를 메인 루프에 넘기고 기다리는 길이 통하는 구성(읽어서 판단. 기기 확인은 `journalctl` 의 `the main loop did not look the service up within 500 ms` 가 없는지) |
| 호스트 바인더 | 포트 udev 규칙이 `/dev/binder` 를 0666 으로 둠(`70-mtk-common.rules:21`), `/etc/gbinder.conf` 의 `ApiLevel = 36`, 이미지의 libgbinder 1.1.55. AIDL 메서드 순서(1~6)와 호스트 쪽 거래 번호·디스크립터 같음 |
| media-hub ↔ 포트 | 환경 변수 이름 `CORE_MEDIA_SERVICE_BACKEND=dmabuf`(`src/service/backend.cpp:39`), 디코더 노드 ACL 규칙의 장치 이름 `mtk-vcodec-dec`. 이 경로는 앱이 자기 GL 로 그리므로 Mir/qtmir 와 맞물리는 곳이 없음(`waylandsink` 로 볼 때만 Mir 4011 + qtmir 외부 텍스처 노드) |

### 2.2 고친 어긋남 (모두 새 커밋, 푸시 안 함)

| # | 어긋남 | 고친 곳 | 확인 |
|---|---|---|---|
| F-1 | **Mir 포장 가지가 더는 포크에 빨리 감기로 올라가지 않았음.** 포크 `t70pro` 가 `9a79ba8` → `00e16b0` 으로 움직였고(패치 0002 터치 배율, 2013 gbm-kms 첫 프레임버퍼) `+t70pro9` 를 가져감. 우리 가지도 `+t70pro9`·`+t70pro10` 을 썼음 | `mir2-kms-l1` `c515f4b` (병합). 우리 항목을 `+t70pro10`(4006~4008·4011~4013)·`+t70pro11`(리뷰 조치)로 올림. `series` 는 0002·2013 뒤에 우리 것 | 깨끗한 `393acd8` 에 패치 열 전체가 `quilt` 로 붙음. 0002·2013 은 우리 패치와 겹치는 파일이 없음. **꾸러미 빌드는 다시 안 함** |
| F-2 | **qtmir 가지도 같음.** 포크 `t70pro` 가 `81ed5254`(버스 정책)로 움직이며 `+t70pro10` 을 가져감 | `qtmir-kms-video` `e2a69d56` (병합, changelog 만 손으로). 영상 항목은 `+t70pro11` | 코드 겹침 없음(저쪽은 `data/…qtmir.conf` 와 changelog). 다시 빌드 안 함 |
| F-3 | **Mir 의 `is_protected` 와 서비스의 `SVB_FRAME_PROTECTED` 뜻이 달랐음.** Mir 는 "GPU 에서 떼어 놓는 버퍼"(보안 힙, 읽지 못한 버퍼, `MIR_PROTECTED_DMABUF_EXPORTERS` 로 보호 취급시킨 보통 메모리)에 1 을 줌. 모듈이 그것을 그대로 깃발로 넘기고, 서비스는 깃발만으로 원본을 MDP 의 **보안 포트**로 읽게 했음(보통 메모리를 보안 핸들로 넘김). 실기 점검표의 "보통 버퍼를 보호 취급시켜 변환기 경로 보기"가 여기서 실패했을 것 | `secure-video-blit` `64f8938`(+`5dc4abf` README 숫자). 깃발은 "결과를 보호 메모리에 두라"만 뜻하고, 원본을 보안 포트로 읽을지는 서비스가 읽은 힙 이름으로만 정함. 프로토콜 2판 그대로, 판 `0.1.0+t70pro3` | `test_core` 에 시험 추가(고치기 전 코드에서 실패함을 확인: `test_core.cpp:227`). 다섯 시험 통과(core 218, mdp-backend 164, client 117, mir-module 52, binder-link 56). 안드로이드 쪽은 같은 소스지만 빌드 안 함 |
| F-4 | **L1 은 `mir:atomic-kms` 여야 하는데, 배율 있는 출력의 첫 프레임버퍼 고침(2013)은 gbm-kms 에만 있었음.** atomic-kms 도 같은 코드: 첫 화면 지우기 프레임버퍼가 논리 크기(1280x800)이고 `set_crtc()` 는 모드 크기(2240x1400)의 원본을 요구 → 커널이 ENOSPC 로 거절 | `mir2-kms-l1` `3388e07`: 패치 `4014_atomic-kms-initial-framebuffer-covers-the-mode.patch` | 패치 열 전체가 붙음. 그 파일을 g++ 15 `-std=c++23 -fsyntax-only -Wall -Wextra` 로 검사(진단 0). **꾸러미 빌드·실행 안 함.** 단위 시험은 이 갈래를 타지 않음 |
| F-5 | **Kleaf 매니페스트에 넣을 커널 커밋이 없었음**(가지와 `t70pro` 를 합친 것은 트리 해시 `63a54fa` 뿐) | `kdm-kms-secure` `3c75335`: `t70pro`(`b99fd38`)를 가지에 병합 | 충돌 없음. 트리가 `63a54fa` = 커널 노트가 74개 소스를 `-Werror` 로 컴파일한 바로 그 트리. 링크·모듈 빌드 안 함 |

### 2.3 남은 어긋남 (간단하지 않거나 소유자·다른 세션의 결정)

| # | 무엇 | 누가 | 막는 것 |
|---|---|---|---|
| O-1 | **포트의 K 환경이 아직 `mir:gbm-kms`.** L1 에는 `MIR_SERVER_PLATFORM_DISPLAY_LIBS=mir:atomic-kms`, `MIR_CLIENT_BUFFER_PASSTHROUGH=1`, `MIR_PROTECTED_BUFFER_CONVERTER=…`(3.4절)가 필요. `~/.config/environment.d` 로는 못 덮음(`65-t70-gfx-mode` 생성기가 뒤에 돌아 이김) → 포트에 스위치가 있어야 실기에서 켤 수 있음. 어느 작업 트리에도 없음 | K 세션(포트) | 2부 C 단계(Mir 를 거친 평면 경로) |
| O-2 | **K 에서 변환 서비스를 켜는 곳이 없음.** `setprop sys.securevideoblit.allow_uids <lightdm uid>,<phablet uid>` 와 `setprop sys.securevideoblit.enable 1` 을 컨테이너가 뜬 뒤 K 에서만 실행하는 유닛이 필요. 목록이 비면 서비스는 모든 호출을 거절 | K 세션(포트) | L1 전체. 기기 라운드 스크립트는 직접 켬 |
| O-3 | **secure-video-blit 가 빌드 시스템에 없음**: 원격 저장소 없음, `host/build-debs.sh` 에 항목 없음(3.2절에 넣을 줄). 옛 커밋 셋에 근거를 댈 수 없는 이름이 남아 공개 때는 기록을 한 커밋으로 합쳐야 함(해시가 바뀌므로 트리 해시 `f1f41303…` 로 대조) | 소유자 | 이미지에 모듈·도구가 들어가는 것 |
| O-4 | **안드로이드 쪽 넣는 법이 노트와 실제 빌드가 다름.** 노트는 `device/teclast/t70pro/halium/halium.mk` 와 LineagePorts 매니페스트를 말하지만, 포트가 실제로 쓰는 것은 `host/build-halium.sh` 가 빌드하는 Halium GSI(`lunch lineage_halium_arm64-bp4a-userdebug`, `device/halium/halium_arm64` 는 원본 고정)임. 그 제품에 꾸러미를 더할 자리가 없음 → 3.5절의 두 방법 중 하나. Soong 빌드는 한 번도 안 됨 | halium 빌드 담당 | 서비스 바이너리 |
| O-5 | **media-hub 포크 저장소가 없음.** 포트 `kms-video` 의 핀이 그 저장소를 가리키므로, 포크보다 먼저 합치면 `build-debs.sh` 가 멈춤 | 소유자 | 일반 영상 경로의 이미지 |
| O-6 | **모듈이 마지막 결과가 풀리면 세션을 바로 닫음**(`mir/svb_mir_converter.c` `release()`). Mir 는 1~2초 두기를 요청. 재생 중에는 Mir 가 늘 한 장 이상 쥐므로 걸리지 않고, 거절 뒤 다시 시도·영상이 잠깐 가려졌다 돌아올 때 첫 변환이 느려지는 정도(동작은 맞음). 늦게 닫으려면 타이머 스레드가 필요해 간단한 고침이 아니라 두었음 | secure-video-blit | 없음(성능) |
| O-7 | **보호 힙 이름 표가 두 벌이고 조금 다름.** Mir(4006): `mtk_svp_region`, `mtk_svp_page`, `mtk_prot_region`, `mtk_prot_page`, `mtk_wfd_region`, `mtk_wfd_page`, `mtk_sec`, `restricted_`. 서비스(`svb_heaps.h`): `mtk_svp_`, `mtk_prot_`, `mtk_wfd_`, `mtk_sec_`, `mtk_2d_fr_`, `mtk_sapu_`, `mtk_tui_`. 이 기기에 있는 힙(`mtk_svp_region*`, `mtk_prot_region*`, `mtk_wfd_region*`, `mtk_mm*`, `system*`)에서는 답이 같음. 평면에 올릴 수 있는 것은 커널 기준으로 영역 힙뿐 | Mir·secure-video-blit | 없음 |
| O-8 | **MDP 출력 형식의 첫 선택.** 서비스는 `XBGR8888` 먼저(순정이 실제로 타는 길이 아님), 설계서는 XRGB8888, 역분석 노트와 커널 노트는 YUYV(순정과 같고 대역폭 절반). Mir 는 주는 대로 받음. 기기에서 `--format YUYV`·`BG24` 를 같이 보고, YUYV 로 정하면 합성기 환경에 `SECURE_VIDEO_BLIT_FORMAT=YUYV` | 실기 뒤 결정 | 없음 |
| O-9 | **커널 가지의 원격 상태가 기록과 다름.** 노트는 "푸시 안 함"인데 빌더의 원격 추적 가지 `gitea/t70pro-kms-secure` 가 `29ce53f` 를 가리킴(누군가 푸시했거나 fetch 로 생긴 것. 제가 한 것은 아니고 빌더에서 Gitea 를 직접 볼 수 없어 확인 못 함). 병합 커밋 `3c75335` 는 빌더에만 있음 | 소유자 | 매니페스트 핀 |
| O-10 | **두 커널 모듈은 같은 빌드의 것이어야 함**: `mediatek_drm_v1.ko`(1단계 목록)와 `mtk_disp_sec.ko`(vendor_dlkm). 하나만 새것이면 보안 버퍼 가져오기가 조용히 실패(`secure-imports: ok=0`). kleaf 의 링크·modpost 는 아직 안 돌았음 | 이미지 빌드 | 2부 secure 단계 |
| O-11 | **Mir 와 qtmir 를 함께 빌드·실행한 적이 없음.** qtmir 는 패치된 머리 파일로만 컴파일됨. 병합 뒤의 Mir(`3388e07`)는 꾸러미 빌드 전 | 빌드 | 이미지 |
| O-12 | **L1 의 소비자(Waydroid K 이미지)는 이 다섯에 없음**: 보호 층을 linux-dmabuf `wl_buffer` 로(보이는 부분은 `wp_viewport`), 영상 버퍼는 MTK 할당기로. 이것이 없으면 실제 L1 재생(설계서 R3)은 못 함. 이번 라운드의 보안 경로는 시험 무늬까지 | Waydroid 세션 | 실제 L1 |
| O-13 | `svb-tool --show` 는 끝낼 때 프레임버퍼를 평면에 둔 채 `RmFB` 함(커널 노트는 합성기에 "먼저 내리고 지울 것"을 권함). DRM 이 평면을 끄는 커밋을 내므로 해는 없고, 화면은 디스플레이 관리자가 다시 뜰 때까지 꺼져 있음 | secure-video-blit | 없음 |
| O-14 | Mir 노트 4절의 "변환기와 함께 `MIR_PROTECTED_DMABUF_EXPORTERS` 를 쓰면 결과 힙 이름도 넣어야 한다"는 secure-video-blit 과 쓸 때는 해당 없음(결과가 늘 `mtk_svp_region-aligned`, Mir 의 기본 표에 있음). F-3 이 들어간 서비스여야 함 | 문서 | 없음 |

### 2.4 설계서(`k-video-l1-plan.md`)와 역분석 노트(`blob/notes/secure-path.md`)가 어긋나는 곳

`<scratchpad>/blob/notes/secure-path.md`(검증 절 포함, 미검증 역분석)를 읽었습니다. 구현은 아래 오른쪽 칸을 따릅니다. `<scratchpad>` = 이 문서를 쓴 맥 세션(`cbb5138b-3f05-4c76-9992-ee878d055518`)의 임시 작업 폴더(`/private/tmp/claude-501/` 아래). 재부팅이나 정리 때 지워질 수 있습니다.

| 주제 | 설계서 | 역분석 노트 | 지금 구현 |
|---|---|---|---|
| 보안 버퍼 가져오기 | PRIME 이 막혀 `5548bfb` 가 필요 | 순정의 사설 ioctl `0xC008644B` 는 마스터면 지금 커널로도 됨. 그리고 MT6789 에는 `disp_sec_cb` 가 없음(V-3) | 설계서가 "된다"고 한 `5548bfb` 는 이 기기에서 돌지 않았고 `e6ec722` 부터 됨(실기 미확인). Mir 는 표준 PRIME, 도구는 `--sec-ioctl` 로 둘 다 시험 |
| 보안 모드 전환 | 커밋 안에서 자동, 더 할 일 없음 | "이번 커밋에 든 평면"만 봐서 UI 만 넘기는 커밋에 보안 모드에서 나옴 | 커널 `9b8ff16`(모든 평면으로 판정, 화면 끄기 포함) + Mir 는 영상 동안 늘 두 평면을 실음 |
| OVL 과 NV12 | "못 읽는다" | 거절하지 않고 RGB565 로 잘못 읽음 | 커널 `a6467d4` 가 `-EINVAL` 로 거절 |
| MDP 출력 형식 | 먼저 XRGB8888, 나중 YUYV | 순정은 YUYV 아니면 RGB888 | 서비스가 셋 다 냄, 첫 선택은 O-8 |
| 색 행렬 | 일반 클라이언트는 `DATASPACE` 를 모름 | 직접 쓸 수 있으나 커밋 사이에 이어지지 않음 | 표준 `COLOR_ENCODING`·`COLOR_RANGE`(`a6467d4`), Mir 가 넣음 |
| 셸 평면 혼합 | 언급 없음 | 이 드라이버의 기본값이 None 이라 꼭 Pre-multiplied 를 넣어야 구멍이 뚫림 | Mir 가 넣음 |
| 펜스 | 끝 펜스를 준다 정도 | 보안 GEM 은 암묵 펜스를 못 봄 → `IN_FENCE_FD` 필수 | Mir 가 스스로 2~4ms 기다리고 끝난 것만 넘김 |
| GPU 와 보호 버퍼 | GPU 는 못 건드린다 | Mali 에 IOMMU 가 없어 가져오기 자체는 성공할 수 있음 | Mir 는 가져오기를 아예 시도하지 않고, 읽지 못한 버퍼도 보호로 취급 |
| 순정의 GPU 합성 | L1 은 GPU 를 거치지 않는다 | 순정은 Mali 보호 모드로 GPU 합성도 함(panfrost 에 없는 기능) | 평면 경로만 |
| 출력 버퍼 | 서비스가 SVP 힙에서 | gralloc 대신 dma-heap 에서 직접 잡으면 kbase 의존을 피함 | 그렇게 함 |
| 움직이는 동안 | 처음에는 기본 방향만 | 애니메이션 중이면 검정으로 물러남 | qtmir 가 프레임마다 새 배치를 주고, 거절은 싱크가 함 |
| 시험 항목 | (없음) | mmap 시도·드라이버 캡처·보통 모드 GPU 읽기 실험은 규칙에 어긋나 뺌 | 이 문서의 점검표에도 없음 |

---

## 3. 빌드 순서와 넣을 값

### 3.1 순서
1. **커널**: `3c75335` 를 `t70pro` 로 올리고(빨리 감기) Kleaf 매니페스트 핀을 바꿔 `host/build-kleaf.sh`. 두 모듈이 같은 빌드에서 나와야 함.
2. **안드로이드(Halium GSI)**: secure-video-blit 저장소가 생긴 뒤 3.5절.
3. **꾸러미**: `mir` → `qtmir`(그 Mir 의 dev 꾸러미로) → `media-hub`, `secure-video-blit`(서로 무관). Lomiri 는 다시 빌드할 필요 없음.
4. **포트**: `kms-video` 병합(media-hub 포크 뒤), L1 환경·서비스 기동(O-1, O-2).
5. 루트 파일시스템·이미지.

### 3.2 `host/build-debs.sh` (지금의 `halium-16.0` `84d751e` 기준)
```
mir_packaging_rev=3388e07053016cf37bfa378bf30358754c511c8f     # 지금 00e16b0869f5cf2c446d962cf2f93d7c9d6a0267
qtmir_rev=e2a69d568e2ab956080003a7b0a7019bcfa559f3             # 지금 81ed5254586f93f5afbc5a658b5bb1a18fc49979
# mir_rev 는 그대로 393acd89c724fe2c8797e6a50248a5ed1b6f79b6

# 포트 kms-video(6befafd)에 이미 들어 있음:
media_hub_url=https://github.com/t70-pro-multi-os/media-hub.git
media_hub_rev=09983520981a1003899eefc9675db0456d758b6d
#   media-hub) fetch media-hub "$media_hub_url" "$media_hub_rev" "$work/media-hub"; build media-hub nodoc nodoc ;;

# 새로 넣을 것(저장소를 만든 뒤. 기록을 합쳐 올리면 해시를 그 커밋으로):
secure_video_blit_url=https://github.com/t70-pro-multi-os/secure-video-blit.git
secure_video_blit_rev=5dc4abfa18cd6dbeb031ff62a8961aeb4c7d749c   # 트리 f1f413032bdb3ffc40199f4ddf35205394d23daa
#   secure-video-blit)
#       fetch secure-video-blit "$secure_video_blit_url" "$secure_video_blit_rev" "$work/secure-video-blit"
#       build secure-video-blit ;;
# 기본 꾸러미 목록(186행)에 secure-video-blit 추가. 빌드 의존: meson pkgconf libglib2.0-dev libgbinder-dev libdrm-dev
```
- 포크에 올릴 것: `mir2-packaging` 의 `t70pro-kms-l1` → `t70pro`, `qtmir` 의 `t70pro-kms-video` → `t70pro`(둘 다 빨리 감기), `media-hub`(새 포크) 의 `t70pro-kms-video` → `t70pro`, `secure-video-blit`(새 저장소, 합친 커밋).
- **쓰면 안 되는 커밋**: Mir 포장의 `6c35ad7`·`5642338`(4013 파일이 잘려 패치 열이 안 붙음).
- 루트 파일시스템에 깔 것: `libsecure-video-blit0`, `secure-video-blit-mir`, `secure-video-blit-tools`(기기 라운드용), 그리고 포트 `kms-video` 가 더하는 `gstreamer1.0-tools`, `v4l-utils`, `gstreamer1.0-gl`. `libdrm-tests`(modetest)는 이미 있음.

### 3.3 Kleaf 매니페스트 (Gitea `lexia/t70pro-kleaf-manifest`, `default.xml`)
```xml
<project path="kernel_device_modules-6.12" name="t70pro-kernel_device_modules-6.12" remote="t70"
         revision="3c753353be98448d775b8a629af1a45b1182e324" upstream="t70pro" dest-branch="t70pro" />
```
- 먼저 `3c75335` 를 그 저장소의 `t70pro` 에 푸시(빨리 감기: `b99fd38` 의 자손).
- 빌드 대상 둘: `//kernel_device_modules-6.12/drivers/gpu/drm/mediatek/mediatek_v2/v1:mediatek_drm_v1`, `//kernel_device_modules-6.12/drivers/gpu/drm/mediatek/mediatek_v2:mtk_disp_sec`.
- 독립 커밋 `29ce53f`(모디파이어 보안 비트 무시)는 지적 밖의 강화라 빼도 되지만, 병합 커밋에는 들어 있음.

### 3.4 포트에 넣을 환경과 기동 (O-1, O-2. 아직 어디에도 없음)
K 구성의 Mir 환경(`gfx-mode-kms.env` 또는 스위치로 켜는 별도 파일). H 구성 환경에는 넣지 말 것.
```
MIR_SERVER_PLATFORM_DISPLAY_LIBS=mir:atomic-kms
MIR_CLIENT_BUFFER_PASSTHROUGH=1
MIR_PROTECTED_BUFFER_CONVERTER=/usr/lib/aarch64-linux-gnu/secure-video-blit/secure-video-blit-mir.so
# MIR_SERVER_CURSOR=null 은 이미 있음. 렌더링 모듈은 gbm-kms 그대로(4008 이 거기 있음).
# 선택: SECURE_VIDEO_BLIT_FORMAT=YUYV (O-8)
```
K 에서만, 컨테이너가 뜬 뒤:
```
setprop sys.securevideoblit.allow_uids "$(id -u lightdm),$(id -u phablet)"
setprop sys.securevideoblit.enable 1
```
컨테이너 쪽에서 K 에도 남아야 하는 것: `v3avpud-64b`, `mtk-vcu`·`mtk-vcodec-*`·`vdec-fmt`, `mdp_drv_mt6789`, `cmdq-sec-drv`, `mtk_sec_heap`·`trusted_mem`·`iommu_gz`, `mtk_disp_sec`, 첫 확인 전까지 화질 서비스(`vendor.mediatek.hardware.pq_aidl-service`).

### 3.5 안드로이드 트리에서 빌드할 것 (O-4)
`~/halium-16` 에서는 아무것도 빌드하지 않았습니다(읽기만). 빌드하는 것은 `host/build-halium.sh <트리> <출력>` 이고, 거기에 다음이 필요합니다.
1. 소스 고정(스크립트의 `pin` 줄들 옆에):
   `pin "$tree/vendor/securevideoblit" https://github.com/t70-pro-multi-os/secure-video-blit main "$svb_rev"` — **호스트 쪽과 같은 커밋**(프로토콜 2판).
2. 시스템 이미지에 넣기, 둘 중 하나:
   - (가) `m CUSTOM_MODULES=securevideoblitd systemimage recoveryramdisk` — 이 트리의 `build/make/core/main.mk:334-341,1147` 에 그 변수가 있음. 설치 목록에 실제로 들어가는지는 빌드해 봐야 앎.
   - (나) `device/halium/halium_arm64` 를 포크해 `device.mk` 에 `PRODUCT_PACKAGES += securevideoblitd` 한 줄(libhybris·recovery 처럼 `t70-pro-multi-os` 포크로 고정).
3. 먼저 따로: `source build/envsetup.sh && lunch lineage_halium_arm64-bp4a-userdebug && m securevideoblitd`. Soong 첫 빌드라 `Android.bp` 속성 오류가 날 수 있음.
4. 나와야 하는 것: `system_ext/bin/hw/securevideoblitd`, `system_ext/etc/init/securevideoblitd.rc`(GSI 에서는 `/system/system_ext/…`).

---

## 4. 증명된 것 / 안 된 것

| | 증명됨(어디까지) | 안 됨 |
|---|---|---|
| 커널 | 74개 소스 `-Werror` 컴파일(트리 `63a54fa`), 단위 시험(가져오기 13묶음, 색·형식, "보호 영상은 혼자" 288가지) | 링크·modpost·모듈 빌드, TEE 와의 실제 동작, 전부 실기 |
| Mir | `ddb7fd6`: 꾸러미 39개 빌드, 단위 시험 atomic-kms 132/133(1 건너뜀)·gbm-kms 113, QEMU 에서 K 부팅 3회(보호 취급 버퍼가 검게, 재시작 0) | 병합 뒤 꾸러미 빌드, 4014 실행, 두 평면 커밋·ARGB 출력 표면(4008)·외부 텍스처(4011) — 미디어텍 카드에서만 도는 갈래 전부 |
| qtmir | `1a71528f`: 세 조합 꾸러미 빌드, 그려 보는 시험 34개 | 실제 Mir 싱크와의 연결, Lomiri 안, 스레드 렌더 루프에서의 동작 |
| secure-video-blit | 호스트 쪽 시험 다섯(주소·UB 검사 포함), deb 빌드(`973c2fa`), 벤더 라이브러리 ABI 는 바이너리 읽기로 | 바인더 트랜잭션 한 번도 실행 안 됨, Soong 빌드, 벤더 라이브러리를 HWC 밖에서 부르는 것, `64f8938` 뒤 deb 다시 빌드 |
| media-hub | 꾸러미 빌드, 자동 시험(되풀이 포함), 소켓·EGL 가져오기(llvmpipe, memfd) | 진짜 V4L2 디코더, panfrost 의 MM21 가져오기, AppArmor 아래 동작 |
| 전체 | 구성요소 사이 인터페이스를 소스로 대조(2.1절) | 둘 이상을 이어서 돌린 적 없음. 실제 L1 재생은 Waydroid K 이미지가 있어야 함 |

---

## 5. 기기 라운드 점검표 (한 번에 묶어서)

전제: 3절의 핀으로 만든 이미지(새 커널 두 모듈, Mir·qtmir `+t70pro11`, media-hub `+t70pro2`, secure-video-blit 꾸러미와 안드로이드 서비스, 포트 `kms-video`). 스크립트 두 개를 태블릿에 둡니다(각 10KB 안쪽. 보내기 전에 소유자에게 묻기).
- `<scratchpad>/k-video-l1-impl/handover-tools/device-round-1-h-readonly.sh`
- `<scratchpad>/k-video-l1-impl/handover-tools/device-round-2-k.sh`

둘 다 문법 검사(`sh -n`)만 했고 기기에서 돌려 본 적은 없습니다. 단계마다 파일 하나를 쓰고 `sync` 하며, `summary.txt` 에 단계별 한 줄을 남깁니다. **보호 버퍼를 매핑·읽기·내보내기 하는 단계는 없습니다.** 읽어 보는 화소는 도구가 보통 메모리에 만든 색 막대뿐입니다.

### 1부: H 구성(평소 부팅), 읽기만 — 설계서 R1
```
sudo sh device-round-1-h-readonly.sh        # 기록: /var/log/t70pro-gpu/k-video-h-<시각>/
```
영상 하나(Qt5 앱이나 Waydroid)를 틀어 둔 채로 돌리면 `c2-hwc-log`, `dmabuf-exporters` 가 채워집니다. 아무것도 켜거나 끄지 않습니다.

| 단계(파일) | 기대하는 줄 | 아니면 |
|---|---|---|
| `modules` | `module mtk_disp_sec: loaded`, `mtk_sec_heap`, `cmdq_sec_drv`, `mdp_drv_mt6789`, `mtk_vcodec_dec` 모두 loaded. `/proc/device-tree/MTEE` 있음, `disp_mtee` 노드 있음·`disp_sec` 노드 없음 | `disp_sec` 노드가 있으면 커널 노트 2절(검수 1번)의 전제가 다른 것 |
| `nodes` | `/dev/video*` 가 1006:system 0660, `/dev/dma_heap/` 에 `mtk_svp_region-aligned`, `/dev/binder` 0666. `/dev/udmabuf` 유무를 적어 둘 것 | `udmabuf` 가 없으면 K 에서 소프트웨어 디코딩 영상이 안 나옴(`CONFIG_UDMABUF`) |
| `dmesg-secure` | `dmesg cmdq_mtee:1` | `0` 이면 보안 GCE 가 TEE 로 가지 않음: 2부 secure 는 뜻이 없음 |
| `drm-state` | `drm-state generic-kms=0`, `drm-state secure-imports: ok=0 failed=0` | 파일에 `generic-kms=` 가 없으면 커널이 새것이 아님 |
| `modetest-planes` | `zpos`, `COLOR_ENCODING`, `COLOR_RANGE`, `pixel blend mode`, `Pre-multiplied`, `IN_FENCE_FD`, `AR24`, `YUYV` 가 모두 0 줄이 아님 | 0 인 것이 Mir 의 평면 고르기를 막음 |
| `kms-video-check` | `video nodes: /dev/video…`, `video capture format …`(`MM21` 뿐인지 선형 `NV12` 도 있는지), `video gstreamer v4l2h264dec …` | 디코더 요소가 없으면 `gstreamer1.0-plugins-good` 확인 |
| `blit-service-files` | `securevideoblitd: in the Android image`, `libdpframework.so` 있음 | 안드로이드 쪽 빌드가 안 들어간 것(O-4) |
| `c2-hwc-log` | (영상을 틀었을 때) C2 의 `useFmt`·`outAfbc` 줄, HWC 의 `mdp_fmt=` | 순정 MDP 출력 형식(O-8)의 근거 |
| H 회귀(눈으로) | 평소 화면·터치·영상 재생이 전과 같음. Waydroid L1 라운드(`l1-device-round.sh`)를 돌리면 재생 중 `drm-state` 가 `secure-mode=1` | 커널 `091076f`·`29ce53f` 가 HWC 갈래를 건드렸는지 |

### 2부: K 구성
K 로 들어가기: `sudo t70pro-gpu-mode panfrost-once` 뒤 다시 시작(다음 부팅은 무엇이 일어나든 kbase). 로그인한 뒤 ssh 나 adb 로:
```
sudo sh device-round-2-k.sh clear      # A. 일반 영상(H.264 표본은 태블릿에서 만듦, 전송 없음)
sudo sh device-round-2-k.sh secure     # B. 변환 서비스 → 보안 버퍼 → 평면 0 (디스플레이 관리자를 15초쯤 멈춤)
# 또는 한 번에: sudo sh device-round-2-k.sh all      기록: /var/log/t70pro-gpu/k-video-k-<시각>/
```

**공통 첫 단계**

| 단계 | 기대하는 줄 |
|---|---|
| `state-start` | `generic-kms=1`, `secure-mode=0`, `secure-imports: ok=0 failed=0` |
| `modetest-planes` | 1부와 같음 |
| `mir-log` | `Selected display driver: mir:gbm-kms`(지금 포트) 또는 `mir:atomic-kms`(O-1 뒤). atomic-kms 이고 통과가 켜져 있으면 `Output DSI-…: client buffers can be shown on plane N, below its content on plane M` |
| `dmesg-start` | `HWC layering data seen` 이 **없어야** 함(있으면 스크립트가 경고) |

**A. 일반 영상 (`clear`)**

| 단계 | 기대하는 줄 | 아니면 |
|---|---|---|
| `sample-h264` | `exit 0`(openh264enc 로 1280x720 4초) | 표본을 못 만들면 `gstreamer1.0-tools` 확인 |
| `video-check` | `video … this user may open it`, ACL `group:video:rw-`; `video decode-vp9 …`/`decode-vp8 …` 와 `video play-file …` 에 `v4l2h264dec` 와 `video/x-raw(memory:DMABuf), format=DMA_DRM, drm-format=NV12:0x0b00000000000001`; `video media-hub …` 에 `dmabuf` | 열지 못하면 udev 규칙·`t70pro-kms-video.service`. 디코더가 멈추면 vpud 가 컨테이너 밖 클라이언트를 거절한 것(`dmesg-video`, logcat) → 설계서 3.3 예비 경로 |
| `video-show` | `video show-waylandsink: exit 124`(10초 재생), `video show-glimagesink: exit 124`. **눈으로**: 색 막대가 맞는 색·위아래로, 타일이 깨지지 않고, 아래쪽에 패딩 줄 없음 | `waylandsink` 만 틀리면 Mir 4011/qtmir 외부 노드 쪽, 둘 다 틀리면 panfrost 의 MM21 |
| `video-show-mir-log` | `qtmir.surfaces: External images (YUV client buffers) are sampled directly`. `External-only client buffers (YUV dma-bufs) cannot be drawn here` 는 없어야 함 | 둘 다 없고 그림도 없으면 Mir 에 4011 이 빠진 것 |
| Qt5 앱으로(손으로) | `journalctl --user -u media-hub` 에 `Using the dmabuf backend`, `V4L2 decoder v4l2h264dec`, `DRM format NV12 modifier 0x0b00000000000001`; 앱 기록에 `frames sent (0 copied)`. 끝까지 본 영상을 다시 틀어도 그림이 나오고 `cannot bind socket` 이 없음 | |

**B. 보안 경로 연기 시험 (`secure` = 서비스 점검 + 화면)**

| 단계 | 기대하는 줄 | 아니면 |
|---|---|---|
| `blit-service-log` | `blit-service … blitter libdpframework.so (build id cfe5a3ea…), protected heap mtk_svp_region-aligned (present)` 와 `registered` | 그 줄이 이유(sphal 로 못 실음, 심볼 없음, build id 다름) |
| `blit-caps` | `exit 0`, 형식 목록이 비어 있지 않음 — **바인더 왕복이 처음 도는 자리** | 비면 uid 목록(`no caller is allowed`) |
| `blit-token-log` | `blit-token … session #N for uid 0 (pid 0, with a liveness token)` 과 `its client is gone, closed` | `pid 0` 이 아니면 컨테이너가 호출자 pid 를 보는 것(해는 없음). 세션이 안 열리면 스크립트가 `--no-token` 으로 다시 해 봄 |
| `blit-normal`, `blit-tiled`, `blit-yuyv`, `blit-xr24`, `blit-rot90` | 각각 `exit 0`(도구가 자기 색 막대를 읽어 비교) | 색이 틀리면 `docs/ABI.md` 의 [미확인] 항목. `blit-bg24` 는 완료 여부만 |
| `blit-count` | 60번의 호출 시간과 완료 시간. 호출이 1~2ms 안쪽이어야 화면 스레드를 잡지 않음 | |
| `blit-protected` | `blit-protected blit 0: slot 0, exporter mtk_svp_region-aligned (protected); …` | `a protected session returned normal memory` 면 힙 설정. `dmesg-blit` 의 MDP·보안 GCE 오류 |
| `state-during-show` | `secure-mode=1`, `secure-fb=1`, `layer-secure=1`, `secure-imports: ok=1 failed=0`, `secure-frames: … err=0`. **눈으로: 8초 동안 패널에 색 막대** | `ok=0 failed=0` = 가져오기 판정이 거짓(두 모듈이 같은 빌드가 아님, O-10). 스크립트가 `--sec-ioctl` 로 한 번 더 해 봄(같은 결과여야 함) |
| `dmesg-secure` | `dmesg … crtc0 secure mode on (generic KMS)` 뒤 `off`. `receive sec buffer in non-sec mode`, `translation fault`, `DSI_UNDERRUN`, `not done after 100 ms`(첫 프레임 한 번 말고)가 없어야 함 | TEE 가 HWC 없이 보안 GCE 세션을 받아 주는지가 여기서 갈림 |
| `state-after-show` | `secure-mode=0`, `secure-switches: enter=1 leave=1` | |
| 끝 | 디스플레이 관리자가 다시 뜨고 화면이 정상 | 안 뜨면 다시 시작(kbase 로 돌아옴) |

**C. Mir 를 거친 평면 경로 (포트에 3.4절 환경이 들어간 뒤에만. O-1)**

1. 통과만 켠 평소 화면: 화면이 전과 같은지(출력 표면이 ARGB8888 이 되는 4008 의 첫 실행). `mir-log` 에 `client buffers can be shown on plane <0번>, below its content on plane <1번>`. 이상하면 `MIR_CLIENT_BUFFER_PASSTHROUGH` 를 빼고 다시 부팅.
2. 보호가 아닌 버퍼로: 시험 클라이언트(`<scratchpad>/k-video-l1-impl/mir-tools/dmabuf-client.c`, 빌더에서 빌드해 옮김)를 Lomiri 환경의 `MIR_PROTECTED_DMABUF_EXPORTERS=udmabuf,system` 과 함께 → 무늬가 평면 0 으로, Mir 기록에 `A client buffer (XR24 640x480) is on the plane below, at …`, 화면 캡처에서 그 자리는 검정, `state` 에서 평면 0 = 그 버퍼. 창을 옮기고(멈춘 채로도), 패널을 내려 덮어 보고, 세로로 돌려 볼 것. `A frame went without the client buffer passed for the plane below …; N so far` 의 숫자를 적을 것.
3. 변환기까지: 같은 클라이언트를 창 크기를 바꿔(확대·축소가 생기게) → 서비스가 보통 메모리를 읽어 보안 버퍼로 내고(F-3) `secure-mode=1`. Mir 기록에 `The protected buffer converter returned memory that is not protected …` 가 없어야 함. `journalctl` 에 `the main loop did not look the service up within 500 ms` 가 없어야 함.
4. 실패 쪽: 서비스를 재생 중에 끔(`setprop sys.securevideoblit.enable 0`) → 화면이 멈추지 않고 약 1초 앞 그림 뒤 검정. 합성기를 `kill -9` 한 직후 `/sys/kernel/debug/dma_buf/bufinfo` 의 `mtk_svp_region-aligned` 버퍼가 0 이 되는지(이름과 개수만 봄).
5. 영상 중 화면 끄기·켜기: `secure-switches` 의 `leave`·`enter` 가 한 번씩, 켜는 순간 쓰레기 화면이나 `translation fault` 없음.

실제 Widevine L1 재생(설계서 R3)은 Waydroid K 이미지가 준비된 뒤입니다(O-12). 그때 볼 것: `dumpsys media.drm` 의 L1, 화면의 영상, 셸 화면 캡처의 검정, `state` 의 `secure-mode=1`·`err=0`.

**끝난 뒤**: H 로 돌아와(다시 시작하면 kbase) 1부의 "H 회귀" 줄을 한 번 더.

---

## 6. 푸시·정리 순서 (소유자 승인 뒤)

1. `mir2-packaging`: `t70pro-kms-l1`(`3388e07`) → `t70pro`. `qtmir`: `t70pro-kms-video`(`e2a69d56`) → `t70pro`. 둘 다 빨리 감기. 그 사이 포크가 또 움직였으면 changelog 번호만 다시 맞추면 됨.
2. `media-hub` 포크를 만들고 `t70pro-kms-video`(`0998352`) → `t70pro`. 그 뒤 포트 `kms-video`(`6befafd`) 병합.
3. `secure-video-blit` 저장소를 만들고 합친 커밋으로(트리 `f1f41303…`). 비공개 Gitea 에 기록째 둘지는 소유자 결정.
4. 커널: `3c75335` → Gitea `t70pro`, 매니페스트 핀.
5. 푸시가 끝난 작업 트리는 지움(빌더 정리 규칙): `~/src/wt/mir2-kms-l1`, `qtmir-kms-video`, `media-hub-kms`, `port-kms-video`, `kdm-kms-secure`, `secure-video-blit`. **원격에 없는 동안에는 지우면 안 됩니다**(특히 `secure-video-blit`, `media-hub-kms`).

이번 작업이 빌더에 남긴 것: 위 작업 트리의 새 커밋뿐입니다. `~/scratch/hand-*`(Mir 패치 열을 붙여 본 트리, secure-video-blit 빌드 폴더)와 `~/logs/hand-*.log` 는 지웠습니다. 공유 체크아웃(`~/ubuntu-touch-t70pro`, kleaf), `~/out/debs`, `~/halium-16` 에는 쓰지 않았고, 공유 chroot 는 머리 파일을 읽기만 했습니다(그 안에서 다른 세션의 빌드가 돌고 있어 복사하지 않음). 주인을 모르는 `~/scratch/vg/mesa`, `~/scratch/kv-gst`, `kv-dpkg-status`, `kv-pkgs.tsv` 는 건드리지 않았습니다.

이번에 쓴 스크립트: `<scratchpad>/k-video-l1-impl/handover-tools/` 의 `svb-commit.sh`, `mir-4014.sh`, `mir-4014-commit.sh`(빌더에 표준 입력으로 넘겨 돌린 것), 그리고 기기 라운드 스크립트 둘.
