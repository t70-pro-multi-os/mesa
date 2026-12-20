# port-video: 포트 저장소 쪽 영상·L1 통합 기록

작성 2026-12-02 저녁, 같은 날 밤 리뷰 조치로 고침. 기기는 만지지 않았습니다. 푸시·fetch 없음. 다른 작업 트리·`~/out`·공유 체크아웃 작업 트리는 건드리지 않았습니다(`port-kms-video` 는 읽기만, 커널·Mir·qtmir 작업 트리도 읽기만).

- 작업 트리: 빌더 `/home/builder/src/wt/port-video-integration`
- 가지: `video-integration` (기준 `halium-16.0` `c2d17db`)
- 끝: `968561e` (리뷰 조치 뒤). 리뷰 전 끝은 `35715c7`(지금은 reflog 에만 있음)
- 원격에 없음 → 푸시 전에는 지우면 안 됨
- `halium-16.0` 은 그사이 `76c3b24`(udev 펜 규칙 한 파일)로 나아감. 이 가지와 겹치는 파일이 없고 `git merge-tree` 로 충돌 없음 → 기준을 옮기지 않음

## 1. 커밋 (오래된 것부터, 리뷰 조치 뒤)

| 커밋 | 내용 | 빼도 되나 |
|---|---|---|
| `71c6185` | `kms-video` `9d24530` 을 옮김: 디코더 노드 ACL(udev 규칙+유닛), K 영상 환경(`gfx-mode-kms-video.env`, `kms-video`, 67 생성기, profile.d), `kms-video-check`. 리뷰 조치: udev 규칙 주석 2곳과 `kms-video` 주석 1곳의 과거형("as they were", "was there before", "as it was")을 현재형으로 | 아니오 |
| `25b3fdc` | `839677d` 의 rootfs 쪽만: `gstreamer1.0-tools v4l-utils gstreamer1.0-gl` | 아니오 |
| `dcf218c` | media-hub 포크 `0998352`(build-debs). 리뷰 조치: 메시지 끝 문단("pinned commit has to be on the fork… before this builds")을 지움, 메시지와 build-debs.sh 주석의 "as before" 를 "mode H keeps its hybris backend" 로 | **예** — 포크를 올리기 전까지 이 커밋을 빼고 빌드 |
| `1141f9c` | rootfs 에 `strace wayland-utils` (항목 4) | — |
| `55069b2` | 항목 2 + O-2: K 의 `kms-planes` 스위치. 리뷰 조치는 아래 2절 | — |
| `968561e` | 항목 3: 컨테이너 점검 결과 주석. 리뷰 조치: PQ 주석과 메시지에 "무엇을 잃는지" 한 문장 | 예 |
| ~~`35715c7`~~ | **뺌**(아래 4절) | — |

모든 커밋: 작성자·커미터 `lexia lim`, `git commit -F`, 경로 지정 추가, 끝줄 `Co-Authored-By: Claude Fable 5.2`. 리뷰 조치는 로컬 가지에서 해당 커밋에 접어 넣음(reset 후 amend + cherry-pick).

`host/build-debs.sh` 의 기존 핀은 바꾸지 않았습니다. 새 핀은 `kms-video` 에서 옮겨 온 `media_hub_rev=0998352…` 하나뿐(`git diff c2d17db HEAD -- host/build-debs.sh | grep _rev=` 로 확인).

## 2. K 세션 환경 값 (항목 2, 핸드오버 O-1·O-2)

### 무엇을 넣었나
- `/usr/share/t70pro/gfx-mode-kms-planes.env`: `MIR_SERVER_PLATFORM_DISPLAY_LIBS=mir:atomic-kms`, **`MIR_SERVER_PLATFORM_RENDERING_LIBS=mir:gbm-kms`(리뷰 조치로 추가)**, `MIR_CLIENT_BUFFER_PASSTHROUGH=1`, `MIR_PROTECTED_BUFFER_CONVERTER=/usr/lib/aarch64-linux-gnu/secure-video-blit/secure-video-blit-mir.so`. 머리에 요구 조건(아래)을 현재형으로.
- **`gfx-mode-kms.env` 에 `MIR_CLIENT_BUFFER_PASSTHROUGH=0`(리뷰 조치)**: kms-planes off 일 때 Mir 4001 이 H 의 스위치 파일 `/var/lib/lomiri-system-compositor/hwc2-device-composition` 을 읽지 않게. 4001 의 `decide()` 가 0/false/no/off 를 끔으로 읽음(mir2-integration 의 패치에서 확인). planes 파일의 1 이 이김: 세션은 EnvironmentFile 이 관리자 환경 뒤에 합쳐짐, 로그인 화면은 kms-greeter 가 planes 줄을 뒤에 export(이름공간 시험에서 on→1, off→0 확인).
- 설정 `/etc/writable/t70pro/kms-planes` (기본 off), `t70pro-gpu-mode kms-planes on|off`.
- `/usr/libexec/t70pro/kms-planes check|publish|env|start|stop`.
  - **`check`(리뷰 조치)**: `/usr/lib/aarch64-linux-gnu/mir/server-platform/graphics-atomic-kms.so.*` 에 4007 의 로그 문자열 `client buffers can be shown on plane` 이 있으면 통과, 없으면 까닭을 stderr 로 말하고 실패.
  - `publish` 는 `wanted && check` 일 때만 `/run/t70pro/kms-planes.env` 를 씀 → 설정이 on 이어도 Mir 에 싱크가 없으면 gbm-kms 그대로, 부팅 기록(t70pro-gpu-mode.service 저널)에 까닭 한 줄.
  - 도구의 `kms-planes on` 은 `check` 가 실패하면 설정을 바꾸지 않고 종료값 1. off 는 언제나 됨.
- 세션 Lomiri: `lomiri-full-greeter.service.d/90-t70-kms-planes.conf` (`EnvironmentFile=-/run/t70pro/kms-planes.env`). 로그인 화면: `kms-greeter` 가 같은 줄을 gfx-mode-kms.env 뒤에 export.
- O-2: `t70pro-kms-planes.service`(조건 /run 파일, `Requisite=`+`After=lxc-android-config.service`) → `setprop sys.securevideoblit.allow_uids <phablet>,<lightdm>`, `enable 1`; 멈출 때 `enable 0`.

### 리뷰 2번(major) 조치와 판단
- 지적: 지금 핀(`mir_packaging_rev=00e16b0`: 패치가 4005 까지, `qtmir_rev=37544621`: 구멍 배치 없음)으로 만든 이미지에서 `kms-planes on` 이면 atomic-kms 첫 프레임버퍼 버그(F-4)로 K 화면이 안 나옴. **맞음.**
- 리뷰가 제안한 가드(변환기 모듈 `secure-video-blit-mir.so` 존재)는 **쓰지 않았음**: `~/src/wt/secure-video-blit/mir/mir_protected_buffer_converter.h` 머리말이 "Written out here so that the module builds without that patched Mir" — 모듈은 패치 안 된 Mir 로도 빌드되므로 그 존재가 Mir 의 4007/4014 를 말해 주지 않음.
- 대신 Mir 자체를 봄: atomic-kms 모듈 안의 4007 싱크 문자열. 실제 파일로 확인:
  - Mir 통합 개발 빌드(`~/scratch/l1-build/dev/mir-obj/lib/server-modules/graphics-atomic-kms.so.23`, 그 세션이 곧 지움): 있음
  - 지금 이미지(`out/rootfs.img` 의 같은 파일): 없음
  - 핀 꾸러미(`~/out/debs/mir-platform-graphics-atomic-kms23_…+t70pro9_arm64.deb`): 없음
- 한계: 4014 는 문자열을 더하지 않음(4015 도 없음). 4007 은 있고 4014 는 없는 Mir 는 mir2 포장 가지의 `ddb7fd6`~`c515f4b` 사이에만 있음 → 핀을 그 중간에 두지 않는 한 가드가 맞음. 요구 조건(4007·4013·4014 + qtmir 구멍 배치)은 env 머리·도구 사용법·커밋 메시지에 적음. qtmir 쪽은 이미지에서 검사하지 않음(없어도 화면이 꺼지지는 않고 구멍이 안 생길 뿐).

### 리뷰 7번(minor, 선택) 조치
- `MIR_SERVER_PLATFORM_RENDERING_LIBS=mir:gbm-kms` 를 planes env 에 넣음(4008 의 ARGB 출력 표면이 gbm-kms 렌더링에 있음). 기본 K(off)는 그대로 Mir 탐색에 맡김(`tests/qemu-kms.sh` 주석: 태블릿은 panfrost 라 스스로 gbm-kms 를 고름).

### 왜 기본 off 인가 (소유자 결정 항목, 변경 없음)
- atomic-kms 는 실기에서 한 번도 돌지 않음. K 의 첫 목표가 화면·UI. 이제 가드도 있어 지금 핀으로는 켤 수 없음.
- 실기에서 한 번의 K 부팅으로 둘 다 보기: (핀이 통합 커밋을 가리키는 이미지에서) `sudo t70pro-gpu-mode kms-planes on` → `sudo systemctl restart lightdm`. 끝나면 off 후 재시작.

### 확인한 것 (빌더, 기기 아님) — 리뷰 조치 뒤 다시 돌림
- `unshare -rm` 이름공간에서 실제 스크립트로(가짜 `/run`, `/etc/writable`, `setprop`, `systemctl`, `id`, Mir 모듈 폴더): 
  - 싱크 있는 모듈(이미지 모듈 + 4007 문자열을 덧붙인 시험용 파일): K+on 에서 4줄 publish(atomic-kms, gbm-kms 렌더링, passthrough 1, 변환기), 로그인 화면 환경 passthrough 1·atomic-kms·gbm-kms 렌더링; off·H 에서 gbm-kms·passthrough 0.
  - 이미지의 실제 모듈(싱크 없음)·모듈 없음: `check` 종료값 1 + 까닭; K+on 부팅에서 publish 안 함 + 까닭 한 줄; K+off 부팅은 메시지 없음; 도구 `kms-planes on` 은 "not switched on; the setting is unchanged" + 종료값 1, 설정 파일 off 그대로, systemctl 호출 없음; `kms-planes off` 는 됨.
  - 나머지(headless, 공백 섞인 값, start/stop setprop `32011,108`, 속성 서비스 없을 때 1초 뒤 실패, usage)는 전과 같음.
  - 도구 사용법이 마지막 줄까지 나옴(usage 범위 4–64).
  - 스크립트: `<scratchpad>/integration/port-video-tools/ns-test.sh` (`<scratchpad>` = 이 문서를 쓴 맥 세션(`cbb5138b-3f05-4c76-9992-ee878d055518`)의 임시 작업 폴더(`/private/tmp/claude-501/` 아래). 재부팅이나 정리 때 지워질 수 있습니다.)
- kms-video 이름공간 시험(`ns-video.sh`): H 에서 환경 없음, K 에서 dmabuf·랭크, access 종료값 0.
- `sh -n`/`bash -n`: 가지가 건드린 스크립트 전부(build-debs.sh, build-rootfs.sh, t70pro-gpu-mode, 67-t70-kms-video, gfx-mode, gpu-mode, kms-greeter, kms-planes, kms-video, kms-video-check, profile.d). 실행 권한 100755 유지.
- 유닛 순서: 이미지 유닛 폴더를 debugfs rdump 로 꺼내 새 유닛을 얹고 `systemd-analyze --root verify multi-user.target graphical.target` → 순환 0(얹기 전 0). `t70pro-kms-planes.service`·`t70pro-kms-video.service` 는 기본 의존성 + `After=` 만(Before= 없음). `tests/image-units-check.sh` 자체와 `tests/qemu-kms.sh` 는 sudo(루프 마운트)가 필요해 돌리지 않음. `systemd-analyze --user --root` 는 259 가 지원하지 않아 사용자 드롭인은 정적 검증 못 함(지시어는 전과 같은 `EnvironmentFile=` 한 줄).
- 빌더 `~/scratch/port-video` 는 지움.

### 남은 것 (기기에서만)
- atomic-kms 로 K 화면이 뜨는지, 4014, 7a0cb7a 의 막힘 커밋 대기 — 핀이 바뀐 이미지에서 첫 실행.
- 커널 팁 `efad6df` 에는 `t70pro-kms-secure`(zpos·색 속성·보안 PRIME)가 없음 → 그 커널로는 Mir 가 `no plane to show client buffers below its content` 를 남기고 평면 경로 없이 atomic-kms 로만 뜸.
- secure-video-blit 꾸러미·안드로이드 서비스가 이미지에 없음(O-3·O-4).
- host `setprop` 으로 `sys.*` 가 써지는지(컨테이너 SELinux).
- `SECURE_VIDEO_BLIT_FORMAT=YUYV`(O-8)는 넣지 않음.

## 3. 컨테이너 쪽 (항목 3, 작업표 (g) VD-03)

- 이미지 `modules.load` 에서 남길 모듈 19개 모두 있음, modules.dep 에서 제외 목록에 기대지 않음(전과 같음).
- 빠진 것은 `mtk-vcodec-sys-api` 하나, 디코딩·L1 에 영향 없음(전과 같음).
- **PQ(화질 서비스)는 K 에서 꺼 둔 채**(DRM 마스터 경쟁). 리뷰 조치로 주석·메시지에 잃는 것을 적음: "those engines keep the driver's defaults: this mode shows the panel without that tuning and without AAL's adjustments to the content". 근거(정적): 커널 `mtk_disp_pq_helper.c` 의 `mtk_drm_ioctl_pq_proxy`(DRM_IOCTL `MTK_PQ_PROXY_IOCTL`)가 `mediatek_drm.h` 의 `mtk_pq_module_type`(COLOR, DITHER, CCORR, AAL, GAMMA, CHIST, C3D, TDSHP, DMDP_AAL, ODDMR)로 나눠 줌; PQ 서비스 구현 `pq_aidl-impl.so` 가 `/dev/dri/card0` 를 씀(blob/INVENTORY.md). 리뷰는 "기기에서 PQ 가 부팅 때 무엇을 쓰는지 알아낼 것"을 요구했으나 기기를 못 만지므로 정적 근거로 쓰고, 실제로 어떤 엔진에 어떤 값이 들어가는지는 tablet_only.
- 위험(그대로): `libdpframework.so` 가 `vendor.mediatek.hardware.pq_aidl-V7-ndk.so` 를 링크. PQ 없이 MDP 블릿이 끝나는지는 기기에서만.
- 선택지(소유자): (a) Lomiri 가 마스터를 잡은 뒤에만 PQ 를 띄우기(VT 전환 틈은 남음), (b) 기본값만 돌려주는 대역 서비스, (c) 커널에서 PQ 의 card0 열기를 마스터로 만들지 않기(예: PQ 를 렌더 노드나 별도 노드로) — (c) 는 커널 세션 몫.

## 4. CAP_SYS_NICE (항목 5) — 커밋을 뺌

- 리뷰 지적(major): systemd 255 사용자 관리자는 시작할 때 `capability_ambient_set_apply(0, false)` 로 자기 ambient 를 비움(`src/core/main.c` 2972행 "Clear ambient capabilities, so services do not inherit them implicitly"). 그래서 (1) 사용자 생성기는 늘 CapAmb=0 → 드롭인이 생기지 않음, (2) 조건을 CapPrm 으로 바꿔도 v255 는 유닛을 `systemd-executor` 를 exec 해서 띄우므로(파일 능력 없음, ambient 0) executor 의 P=0 → `PR_CAP_AMBIENT_RAISE` EPERM → 218/CAPABILITIES → Lomiri 가 안 뜸. 리뷰어가 둔 v255 소스(`review-port-video/sd255/main.c`, `capability-util.c`, `exec-invoke.c`)로 확인: **맞음.** 내 확인(setpriv 로 생성기에 ambient 를 직접 준 것, `systemd-analyze verify`)은 이 길을 시험하지 못했음.
- 커널 쪽이 이미 다른 길로 정함(`integration/kernel-panfrost.md` 34행): "그 프로세스가 가진 파일 가운데 하나가 지금 어느 DRM_MODESET 장치의 DRM 마스터이면 HIGH 허용". K 의 Lomiri(세션·로그인 화면 모두)는 logind 가 준 card0 fd 를 마스터로 쥐므로 능력이 필요 없음. 그 노트 42행도 "포트 소유자 파일에 할 일은 없음".
- 그래서 `35715c7` 은 이 가지에서 뺌(나중을 위해 남겨 두지도 않음: 255 에서는 동작하지 않는 방식). 리뷰 (b) 안(파일 능력을 준 Lomiri 사본)은 AT_SECURE 로 LD_PRELOAD 가 버려져 libhybris 정적 TLS 우회(kms-greeter 주석)가 깨지므로 쓰지 않음 — 커널 노트도 같은 결론.
- 남은 것: Mir/qtmir 가 HIGH 문맥을 요청해야 효과(리뷰: mir2-integration·qtmir-integration·mesa-feat 에 `EGL_CONTEXT_PRIORITY` 요청 없음) — MQ 몫.

## 5. 리뷰 지적별 처리 요약

| # | 심각도 | 처리 |
|---|---|---|
| 1 | major | 35715c7 뺌(4절). CapAmb 시험은 고치지 않음 |
| 2 | major | Mir 싱크 검사(`kms-planes check`) + publish/도구 가드 + 요구 조건 문장. 변환기 모듈 가드는 근거가 틀려 안 씀(2절) |
| 3 | minor | `gfx-mode-kms.env` 에 PASSTHROUGH=0, planes env 의 "which Mir also reads…" 삭제 |
| 4 | minor | media-hub 메시지 끝 문단 삭제 |
| 5 | minor | PQ 주석·메시지에 잃는 것 한 문장(정적 근거), 열린 점에 PQ 동등 |
| 6 | minor | udev 규칙 문장 현재형(+ 같은 종류 2곳 더: 규칙 끝줄, kms-video 머리, build-debs 주석 "as before") |
| 7 | minor(선택) | RENDERING_LIBS=mir:gbm-kms 를 planes env 에 |

## 6. 포트 쪽에서 남은 열린 점

1. (소유자) `kms-planes` 기본값: 실기 확인 뒤 on 으로 — `t70pro-gpu-mode` 기본값과 publish 조건 한 곳.
2. (소유자·빌드) **`mir_packaging_rev`·`qtmir_rev` 가 4007·4013·4014(·4015)와 qtmir 구멍 배치(`1a71528f`, 통합 가지 `1501ffd5`)를 가리키기 전에는 kms-planes on 실기 라운드를 하지 말 것.** 지금 핀으로 만든 이미지에서는 도구가 on 을 거절함. 핸드오버 실기 점검표 C 단계도 그 전제.
3. (소유자) media-hub 포크를 만들고 `0998352` 를 `t70pro` 에 올리기 전까지 `dcf218c` 를 넣으면 build-debs 가 멈춤.
4. (빌드) secure-video-blit 꾸러미를 build-debs·rootfs 에 넣는 것은 저장소가 생긴 뒤(O-3).
5. (기기) PQ 없이 MDP 블릿이 끝나는지; PQ 동등(화질 튜닝·AAL)을 K 에서 어떻게 채울지(3절 선택지).
6. (기기) host setprop 으로 `sys.securevideoblit.*` 가 써지는지, securevideoblitd 가 뜨는지.
7. (기기) atomic-kms 실기 첫 실행: 화면, 프레임 속도, 통과 켠 출력 표면 ARGB(4008).
8. (Mir/qtmir) HIGH 우선순위 문맥 요청. 포트는 할 일 없음(커널이 마스터 규칙).
9. 실기 점검표의 `mir-log` 기대 줄: kms-planes off 면 `mir:gbm-kms`, on 이면 `mir:atomic-kms` 와 렌더링 `mir:gbm-kms`.
