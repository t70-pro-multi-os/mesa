# L1 / secure-video-blit: 호스트(우분투 터치) 쪽 기록 (O-1, O-2, O-3)

2026-12-04 밤. 기기는 만지지 않았습니다. 푸시 없음.

- 작업 트리: 빌더 `/home/builder/src/wt/port-svb-host`, 가지 `svb-host` (기준 `halium-16.0-next` `1ff7c27` 로 다시 올림)
- 커밋(검토 지적을 고친 뒤 다시 쌓음, 끝 `afe06805470e6181c4da5b0e2fa6c1d476b4357d`):
  - `91ac641` secure-video-blit: its package and service from the private source
  - `d12aff6` kms-planes: start fails when the container does not run the blitter service
  - `afe0680` tests: kms-planes-test, the mode K planes switch offline
- 원격에 없음 → 푸시·병합 전에는 작업 트리를 지우면 안 됨
- 아래 본문은 첫 판(`d2b3b0a`·`fa54104`) 기록이고, 바뀐 것은 맨 끝 "검토 지적 고침" 절에 있음

## 먼저 알 것: O-1·O-2 는 이미 기준 가지에 있었음

`halium-16.0-next` 에 `kms-planes` 스위치가 이미 O-1 과 O-2 를 다 갖고 있습니다(port-video.md 2절의 것이 병합돼 있음).
- `gfx-mode-kms-planes.env`: `mir:atomic-kms`, 렌더링 `mir:gbm-kms`, `MIR_CLIENT_BUFFER_PASSTHROUGH=1`, `MIR_PROTECTED_BUFFER_CONVERTER=/usr/lib/aarch64-linux-gnu/secure-video-blit/secure-video-blit-mir.so`
- `t70pro-kms-planes.service`: K + 스위치 on 일 때만(`ConditionPathExists=/run/t70pro/kms-planes.env`) `allow_uids`(phablet, lightdm)·`enable 1`, 멈출 때 `enable 0`. `t70pro-gpu-mode kms-planes off` 가 유닛을 멈춤.

그래서 스위치를 하나 더 만들지 않았습니다. "kms-planes 와 어떻게 겹치나"의 답은 "같은 스위치 하나"입니다. 새 스위치를 만들면 둘 다 atomic-kms 를 고르면서 한쪽 off 가 다른 쪽을 되돌리는 문제가 생기므로, 있는 것을 그대로 쓰고 시험으로 고정했습니다.
이 가지가 O-1·O-2 에 더한 것은 `tests/kms-planes-test.sh` 뿐입니다(오버레이 파일은 한 줄도 안 바꿈).

## O-3

- `host/private-sources.sh` (새 파일): 비공개 소스의 이름·Gitea 주소·커밋 표, 빌더의 미러(`~/.cache/t70pro/private-sources/<이름>.git`, `T70_PRIVATE_SOURCES` 로 바꿈).
  - `fetch [미러 폴더]`: Gitea 가 보이는 곳(맥)에서 실행. 가지 전부를 가져오고 고정 커밋이 없으면 실패.
  - `check`, `path <이름>`(없으면 빌드가 멈추고 fetch 명령을 말함), `rev <이름>`.
  - 맥의 bash 3.2 에서도 돎(실제로 맥에서 fetch 를 돌려 빌더 미러를 채움).
- `host/build-debs.sh`: `secure-video-blit` 항목(기본 꾸러미 목록에도). 주소는 `private-sources.sh path`, 커밋은 `rev`.
- `host/build-rootfs.sh`: `secure-video-blit-mir secure-video-blit-tools` (라이브러리는 의존으로 따라옴).
- `RECOVERY.md`: 2절 표에 한 줄, 3절에 미러 채우는 단계.
- 실제 빌드: `flock ~/.cache/t70pro/debs-build.lock host/build-debs.sh ~/out/svb-host/debs secure-video-blit` → 종료값 0, meson 시험 5/5 통과. 결과는 `~/out/svb-host/debs/`.
- 깔리는 파일:
  - `libsecure-video-blit0`: `/usr/lib/aarch64-linux-gnu/libsecure-video-blit.so.0.1.0`, `.so.0` 링크 (의존: libc6, libgbinder, libglib2.0-0t64)
  - `secure-video-blit-mir`: `/usr/lib/aarch64-linux-gnu/secure-video-blit/secure-video-blit-mir.so` (환경 파일이 가리키는 경로와 같음 — 시험이 확인)
  - `secure-video-blit-tools`: `/usr/bin/svb-tool`, `/usr/bin/svb-mock-service`
  - `libsecure-video-blit-dev`: 머리 파일 셋, `.pc`, `.so` 링크 (이미지에는 안 넣음)
- 빌드 chroot 에서 `apt-get install -s` 로 세 꾸러미 설치 모의: libglibutil·libgbinder 만 더 끌려옴(rootfs 매니페스트에 이미 있음).
- 지금 이미지(`port-next/out/rootfs.img`)의 Mir atomic-kms 모듈: 싱크 문자열 있음(→ `kms-planes on` 이 거절되지 않음), `mir_protected_buffer_converter_open` 을 찾음. 빌드한 모듈이 그 심볼을 내보냄.

### 안드로이드 쪽(O-4) 담당에게
`host/build-halium.sh` 는 건드리지 않았습니다(안드로이드 쪽 몫, 그리고 트리에 `Android.bp` 를 넣는 일이라 확인 없이 넣으면 공유 트리 빌드가 깨질 수 있음). 같은 미러를 이렇게 쓰면 됩니다:
```
here="$(cd -- "$(dirname -- "$0")/.." && pwd)"
pin "$tree/vendor/securevideoblit" "$("$here/host/private-sources.sh" path secure-video-blit)" main \
    "$("$here/host/private-sources.sh" rev secure-video-blit)"
```
(`pin` 의 clone·fetch 가 로컬 bare 저장소 경로로 그대로 됨. 미러에는 `main` 가지가 있음.) 넣은 뒤 RECOVERY 3절의 "host/build-debs.sh does so" 문장에 build-halium.sh 를 더하면 됩니다.

## 확인한 것 (빌더, 기기 아님)

- `tests/kms-planes-test.sh ~/out/svb-host/debs` → 93개 ok, `kms-planes-test: passed`
  - H: 스위치 on/off/없음 모두 게시 없음, `mir:wayland`·`mir:egl-generic`, 통과·변환기 변수 없음
  - K off: `mir:gbm-kms`, 통과 0, 변환기 없음(세션·로그인 화면)
  - K on: 세션·로그인 화면 모두 `mir:atomic-kms`, 렌더링 `mir:gbm-kms`, 통과 1, 변환기 경로
  - K headless·싱크 없는 Mir: 게시 없음, 도구 on 거절
  - start: `setprop allow_uids 32011,108` → `enable 1`; stop: `enable 0`; 컨테이너 없으면 start 실패·속성 안 씀
  - 도구: K 에서 on → 유닛 restart, off → 유닛 stop·게시 삭제; H 에서 on → 설정만 저장(다음 K 부팅용), 게시 없음
- 유닛 순서: `port-next/out/rootfs.img` 의 `/usr/lib/systemd`·`/etc/systemd` 를 debugfs rdump 로 꺼내 작업 트리 유닛을 얹고 `systemd-analyze --root verify multi-user.target graphical.target` → 얹기 전 0, 뒤 0. (`tests/image-units-check.sh` 자체는 sudo 루프 마운트라 같은 방법을 마운트 없이 함.)
- `bash -n`: build-debs.sh, build-rootfs.sh, private-sources.sh, kms-planes-test.sh. `sh -n`: kms-planes, gpu-mode, kms-greeter, t70pro-gpu-mode, 65-t70-gfx-mode, 라운드 스크립트.
- `python3 -B -m unittest discover -s tests/switches`: 43개 중 1개 실패 — **기준 가지에서도 같은 실패**(`test_text_rules`: README 의 gpu-bench 문단 "conditions were not met" 의 과거형). 이 가지와 무관, 고치지 않음(gpu-bench 담당).

## 안 한 것 / 기기에서만

- rootfs·이미지 빌드는 안 함(꾸러미 목록만). 다음 이미지 빌드 때 `~/out/svb-host/debs/*.deb` 를 그 저장소에 넣거나 `build-debs.sh <저장소> secure-video-blit`.
- 기준 가지의 `mir_packaging_rev=00e16b0`·`qtmir_rev=3754462` 는 그대로 둠. 지금 이미지는 `+t70pro12` Mir 로 만들어졌는데(`~/out/debs-next`) 가지의 핀은 옛 값 — 핀으로 새로 빌드하면 `kms-planes on` 이 거절됨. 통합 담당이 맞출 것.
- 기기: 호스트 `setprop` 으로 `sys.securevideoblit.*` 가 써지는지(컨테이너 SELinux), 서비스가 뜨는지, atomic-kms 로 K 화면이 뜨는지, 변환기 왕복.
- `SECURE_VIDEO_BLIT_FORMAT`(O-8)는 넣지 않음.

## 기기 라운드 2부 (소유자가 할 일은 스위치 하나)

같은 폴더의 `device-round-2-k.sh` 가 HANDOVER 5절 2부 스크립트의 새 판입니다(`sh -n` 만 함).
1. 아무 구성에서 한 번: `sudo t70pro-gpu-mode kms-planes on` (설정은 부팅을 넘어 남음. H 에서는 저장만 됨)
2. K 부팅: `sudo t70pro-gpu-mode panfrost-once` 뒤 다시 시작 (K 로 들어가는 기존 절차)
3. `sudo sh device-round-2-k.sh all`

바뀐 점:
- 첫 단계 `switch`: 게시된 환경, `kms-planes check`, 유닛 상태, `sys.securevideoblit.enable`·`allow_uids`·`init.svc.securevideoblitd`, 모듈·도구 파일, 돌고 있는 lomiri 의 `MIR_*` 환경을 적음.
- 스크립트가 서비스를 직접 켜지 않음. 스위치가 off 면 `blit`·`secure` 는 한 줄 남기고 건너뜀.
- root 가 `svb-tool` 을 돌리므로 스크립트가 도는 동안만 목록 앞에 uid 0 을 더하고, 끝날 때 `kms-planes start` 로 유닛의 목록(phablet, lightdm)을 되돌림.
- 기대 줄: `switch published: MIR_SERVER_PLATFORM_DISPLAY_LIBS=mir:atomic-kms …`, `switch unit: active`, `switch enable: 1`, `switch allow_uids: 32011,<lightdm>`, `switch service: running`, `mir-log … Selected display driver: mir:atomic-kms`, `client buffers can be shown on plane`.
- 끝난 뒤 끄기: `sudo t70pro-gpu-mode kms-planes off` (서비스는 바로 꺼지고, Lomiri 는 다음 시작부터 gbm-kms).

## 빌더에 남긴 것

- `~/src/wt/port-svb-host` (가지 `svb-host`, 푸시 전 삭제 금지)
- `~/out/svb-host/debs/` (꾸러미 넷 + 색인)
- `~/.cache/t70pro/private-sources/secure-video-blit.git` (Gitea 미러, 다시 받을 수 있음)
- `~/.cache/t70pro/debs-chroot/build/` 는 build-debs.sh 가 남긴 그대로(다음 실행이 비움)
- `~/scratch/svb-host`, `~/logs/svb-host-debs.log` 는 지움


## 검토 지적 고침 (2026-12-04 밤, 두 번째 판)

### 고친 것
1. **build-halium.sh 가 비공개 소스를 받음 (O-4, 주요 지적 1)**: 미러 경로·커밋을 맨 앞에서 변수로 읽고(`securevideoblit_url`·`_rev`), `pin "$tree/vendor/securevideoblit" … main …`, `m CUSTOM_MODULES=securevideoblitd systemimage recoveryramdisk`, 그리고 묶기 전에 이미지 안에 `/system/system_ext/bin/hw/securevideoblitd`·`/system/system_ext/etc/init/securevideoblitd.rc` 가 있는지 debugfs 로 확인(없으면 멈춤). RECOVERY 3절·README·private-sources.sh 머리말에 build-halium.sh 를 적음.
   - 확인한 방법: 공유 트리(`~/halium-16`)는 그때 다른 세션의 Waydroid 빌드가 돌고 있어 **건드리지 않음**. 사용자·마운트 네임스페이스 안에서 트리 위에 overlayfs 를 얹고(쓰기는 전부 `~/scratch` 의 위층으로), 그 안에서 `build-images.sh restore` 와 같은 순서로 Halium 상태로 되돌린 뒤, 스크립트의 pin 부분을 그대로 돌리고 `OUT_DIR=~/out/svb-android/…` 로 빌드.
   - `m securevideoblitd` (lunch `lineage_halium_arm64-bp4a-userdebug`): **성공**(Soong 이 Android.bp 를 처음 읽음, 3964 단계, 10분 45초). 깔린 파일은 정확히 둘: `system/system_ext/bin/hw/securevideoblitd`(87096 바이트, aarch64 PIE), `system/system_ext/etc/init/securevideoblitd.rc`(소스의 것과 같음). NEEDED: libbinder_ndk, liblog, libvndksupport, libc++, libc, libm, libdl — 모두 지금 GSI(`~/out/hourly/halium` 의 android-rootfs.img)에 이미 있음. AIDL 은 정적(`vendor.securevideoblit-ndk.a`)이라 따로 깔리는 것 없음.
   - `CUSTOM_MODULES`: `m CUSTOM_MODULES=securevideoblitd nothing` 뒤 `ninja -t inputs …/system.img` 가 `vendor/securevideoblit/` 소스 12개를 새로 가짐(없이 만든 그래프에서는 0개, 다른 차이 없음). 이 제품의 system.img 는 Make 가 만드는 이미지(`USE_SOONG_DEFINED_SYSTEM_IMAGE`·`PRODUCT_SOONG_DEFINED_SYSTEM_IMAGE` 둘 다 비어 있음)라 설치 폴더에 깔린 것이 그대로 들어감.
   - 이미지 확인 줄: 지금 GSI 이미지 → "the system image has no /system/system_ext/bin/hw/securevideoblitd" 로 멈춤, 두 파일을 debugfs 로 써 넣은 사본 → 통과, 하나만 넣은 사본 → 멈춤.
   - **안 한 것**: `systemimage` 전체 빌드(약 2시간, 남는 디스크 90GB 로는 별도 출력 폴더에 못 만듦). 새 이미지 안의 두 파일은 스크립트의 확인 줄이 첫 전체 빌드에서 판정함.
   - **안 한 것**: Waydroid 제품에서의 Soong 분석. 시도했을 때 실제 트리가 이미 Halium 상태로 돌아가 있어 제품이 없었음. build-halium.sh 가 돈 뒤에는 `vendor/securevideoblit` 이 트리에 남고 Waydroid 빌드도 그 Android.bp 를 읽음(같은 LineageOS 23.2 소스, 의존은 libbinder_ndk·liblog·libvndksupport 뿐).
2. **미러가 없을 때 바로 멈춤 (주요 지적 2)**: build-debs.sh 는 꾸러미 목록을 정한 직후, 목록에 secure-video-blit 이 있으면 `secure_video_blit_url`·`_rev` 를 일반 대입문으로 읽음. 빈 미러로 돌리면 chroot 를 만들기 전에 종료값 1, 마지막 줄이 fetch 명령. build-halium.sh 도 같음(트리를 건드리기 전).
3. **Mir·qtmir 핀 (주요 지적 3)**: 바꾸지 **않음**. `+t70pro12` 를 만든 커밋(mir2-packaging `9b0b636`, qtmir `27f745d3`)은 빌더에만 있고 GitHub 포크에는 없음(`git ls-remote`: `t70pro`=`00e16b0`, `t70pro-kms-l1`=`3388e07`; qtmir `t70pro`=`3754462`). 핀을 그 값으로 바꾸면 build-debs.sh 가 받지 못해 멈춤. 푸시는 제 일이 아님. → **병합 메모**: 두 포크에 그 커밋이 올라가고 핀이 바뀌기 전까지, 이 가지로 만드는 이미지는 Mir·qtmir 를 `~/out/debs-next` 의 `+t70pro12` 꾸러미로 써야 `kms-planes on` 이 받아들여짐.
4. **fetch 의 도달 가능성 (작은 지적)**: `has_pin` 이 "미러의 가지 중 하나가 그 커밋을 포함"을 봄(`git for-each-ref --contains`). 검토자는 check·path 에는 객체 확인을 남기라 했지만 셋 다 같은 확인으로 함: 미러의 가지는 마지막 fetch 때의 Gitea 가지이므로, 가지에서 빠진 커밋으로 빌드가 계속되는 것이 바로 막으려던 경우. 가짜 원격(가지가 다른 커밋을 가리킴, `url.insteadOf`)으로 fetch → 실패, 그 뒤 check·path 도 실패. 맥 `/bin/bash` 3.2 에서 `check` 통과.
5. **서비스가 없는 이미지에서 유닛이 active 로 보이던 것 (작은 지적)**: `kms-planes start` 가 속성을 쓴 뒤 `init.svc.securevideoblitd` 가 `running` 이 될 때까지 5초 기다리고, 아니면 실패("the container has no securevideoblitd; protected video stays black" / "…is <상태>"). 시험에 getprop 대역과 세 경우(running·없음·restarting) 추가.
6. **가지를 `1ff7c27` 위로 다시 올림**, 고침은 원래 커밋에 접어 넣음.

### 하지 않은 작은 지적과 이유
- `svb-mock-service` 를 이미지에서 빼기: secure-video-blit 에 새 커밋(꾸러미 나누기)과 Gitea 푸시가 있어야 함. 다음 secure-video-blit 커밋 때 같이.
- 꾸러미 저장소: 스크립트는 그대로. 다음 이미지 때 `host/build-debs.sh <이미지의 저장소> secure-video-blit` 로 그 저장소에 넣고 `~/out/svb-host` 를 지울 것.

### 다시 돌린 것
- `flock -n ~/.cache/t70pro/debs-build.lock host/build-debs.sh ~/out/svb-host/debs secure-video-blit` → 종료값 0, meson 5/5, 꾸러미 넷 다시 만들어짐.
- `tests/kms-planes-test.sh ~/out/svb-host/debs` → ok 97줄, `kms-planes-test: passed`.
- `tests/switches`: 43 중 1 실패(`test_text_rules`, README gpu-bench 문단의 "were"). 기준 가지와 같음.
- 유닛 순서 확인(systemd-analyze)은 다시 안 돌림: 유닛 파일은 주석만 바뀜.

### 알아 둘 것: 가지 `svb-android`
제가 일하는 동안 다른 작업자가 `~/src/wt/port-svb-android`(가지 `svb-android`)를 제 옛 끝 `999c585` 에서 만들고, 그때의 제 미커밋 변경을 `~/scratch/halium-svb/host-wip.patch` 로 가져가 얹어 놓았음(build-halium.sh·README·RECOVERY 가 제 것과 같은 내용, 단 이미지 확인 줄은 pipefail 고침 전의 판). `999c585` 는 이제 `svb-host` 에 없는 커밋이므로, 그 가지는 `afe0680` 위로 다시 올리고 겹치는 부분은 버려야 함. 그 작업자는 `~/src/wt/halium-16-svb`(트리 스냅숏)에서 빌드 중이었음.

### 빌더에 남긴 것 / 지운 것
- 남김: `~/src/wt/port-svb-host`, `~/out/svb-host/debs/`, `~/.cache/t70pro/private-sources/`
- 지움: `~/scratch/svb-android`(overlay 위층), `~/scratch/svb-fix`, `~/out/svb-android`(11GB), `~/logs/svb-android-*.log`, `~/logs/svb-host-debs.log`
- 제 것이 아니라 두었음: `~/scratch/halium-svb`, `~/logs/halium-svb-m.log`, `~/scratch/svb-clean.py`, `~/scratch/svb-squash.msg`
