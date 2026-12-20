# L1 / secure-video-blit: 안드로이드 쪽 기록 (O-4)

2026-12-04 밤 ~ 12-05 01:30. 기기는 만지지 않았습니다. 푸시 없음. 공유 트리 `~/halium-16` 에는 아무것도 쓰지 않았습니다.

## 결론

- `m securevideoblitd` (lunch `lineage_halium_arm64-bp4a-userdebug`): 고침 없이 빌드됨. secure-video-blit 는 `47c013e` 그대로, 새 가지·커밋 없음.
- 이미지에 넣는 방법: HANDOVER 3.5 의 (가) `CUSTOM_MODULES`. 실제 `systemimage` 전체 빌드로 두 파일이 들어가는 것을 확인. `device/halium/halium_arm64` 는 원본 고정 그대로(포크 안 만듦).
- 포트 쪽 변경은 `svb-host` 가지의 것(`91ac641`: `host/build-halium.sh`, `host/private-sources.sh`, RECOVERY 3절, README)과 한 글자도 다르지 않아, 제 가지 `svb-android` 에는 **제 커밋이 없습니다**(끝 = `svb-host` 의 `afe0680`). 제가 더한 것은 그 스크립트를 처음부터 끝까지 실제로 돌린 결과입니다.
- 결과물: `~/out/halium-svb/halium_halium_arm64.tar.xz`, `ramdisk-recovery.img` (다음 이미지 빌드에 그대로 쓸 수 있음).

## 다른 작업자와 겹친 일

시작했을 때 호스트 쪽 작업자(`port-svb-host`)가 검토 지적을 받아 `host/build-halium.sh` 까지 고치는 중이었습니다(같은 O-4). 그쪽은 `m securevideoblitd` 와 ninja 그래프까지만 확인했고 전체 이미지는 디스크 때문에 안 만들었습니다(`host-side.md` "검토 지적 고침"). 그래서 이렇게 나눴습니다.
- 스크립트 글: 그쪽 것을 그대로 씀. 처음에는 그쪽의 미커밋 변경을 가져다 얹어 빌드했고(1차 전체 빌드), 그쪽이 `afe0680` 으로 확정한 뒤 제 가지를 그 커밋으로 옮겨 스크립트를 한 번 더 돌렸습니다(2차, 증분). 두 판의 차이는 이미지 확인 줄의 `debugfs | grep -q`(pipefail 에서 거짓 실패 가능) → here-string 하나뿐이고, 2차가 고친 판입니다.
- 가지 `svb-android`: `halium-16.0-next` 에서 만든 뒤 `svb-host` 로 빨리 감기. 고유 커밋 없음 → 병합할 것이 없고, 작업 트리 `~/src/wt/port-svb-android` 는 지워도 잃는 것이 없습니다.

## 빌드를 어떻게 격리했나

`~/halium-16` 은 Waydroid 세션이 같이 쓰고, 그 세션의 스크립트(`~/scratch/wd-vendor-sv.sh`)가 sync → 빌드 → restore 를 되풀이하고 있었습니다(22:57 에 한 번 끝남, 00:51 에 다시 시작해 00:54 에 트리를 Waydroid 상태로 바꿈, 01:24 restore). 제 전체 빌드(23:18~01:01)와 겹쳤으므로 실제 트리에서 돌렸다면 서로 깨졌을 것입니다.

1. 트리가 Halium 상태일 때(23:02) `cp -a --reflink=always ~/halium-16 ~/src/wt/halium-16-svb` (btrfs, 2분, 추가 공간 거의 없음. `out/` 19GB 도 같이 → 호스트 도구·공용 중간물을 다시 씀).
2. `sudo unshare -m` 으로 만든 마운트 네임스페이스 안에서만 그 사본을 `/home/builder/halium-16` 에 bind (`android/ns.sh`). 스크립트는 고치지 않고 `host/build-halium.sh ~/halium-16 ~/out/halium-svb` 그대로 실행. 밖에서는 실제 트리가 그대로 보임.
3. 끝난 뒤 사본 삭제.

실제 트리에 `vendor/securevideoblit` 을 넣지 않은 이유: 다른 세션이 그 트리에서 빌드 중이었고, 넣는 일은 `host/build-halium.sh` 의 pin 줄이 다음 실행 때 스스로 합니다. Waydroid 제품에서 그 `Android.bp` 가 읽히는 것은 아직 아무도 돌려 보지 않았습니다(아래 "남은 것").

## 한 것과 결과

| 단계 | 명령 | 결과 |
|---|---|---|
| 소스 | 사본에서 `git clone -b main ~/.cache/t70pro/private-sources/secure-video-blit.git vendor/securevideoblit`, `checkout --detach 47c013e…` (스크립트의 pin 과 같은 동작) | `47c013e secure-video-blit: protected video frames in a form the display planes take`, 작업 트리 깨끗 |
| 모듈만 | `m -j8 securevideoblitd` | `#### build completed successfully (09:10 (mm:ss)) ####`, 1494 단계. 깔린 것: `system/system_ext/bin/hw/securevideoblitd`(87096 바이트, aarch64 PIE, NEEDED libbinder_ndk·liblog·libvndksupport·libc++·libc·libm·libdl), `system/system_ext/etc/init/securevideoblitd.rc` |
| 전체 1차 | `host/build-halium.sh ~/halium-16 ~/out/halium-svb` (CUSTOM_MODULES 판) | `#### build completed successfully (01:45:20 (hh:mm:ss)) ####`, 69013 단계, 이미지 확인 통과, 종료값 0. 사본의 `out/` 47GB |
| 대조 | 같은 사본에서 `m systemimage` (CUSTOM_MODULES 없이) | 빌드가 `Removed file that is no longer installed: …/securevideoblitd`, `…/securevideoblitd.rc` 로 두 파일을 스스로 지우고 이미지를 다시 만듦 |
| 전체 2차 | `afe0680` 의 `host/build-halium.sh` 로 다시 | `#### build completed successfully (05:12 (mm:ss)) ####`, 종료값 0 |

2차 결과의 해시:
- `halium_halium_arm64.tar.xz` `f11dab584bdefd013ed969c68ed76644c2c92dd0869863fcd0cd95caa98d332a`
- `ramdisk-recovery.img` `a8a7aa60d5318358e6026e19b8e903027a2b665acc267105f2e55b7f5ac1cdd0`
- 안의 `android-rootfs.img` `f3984e12779b9cf16a523191a292a65de194a1772a6e56ad96d6d66342187734` (420,225,024 바이트. 지금 이미지의 것은 420,139,008)
- 안의 `securevideoblitd` `98d4ffb4448655c14b6d1bcb8dde646e56d6339f6e08fb799f8b48664810bf45`, rc 는 소스의 것과 `cmp` 로 같음

### 이미지 비교 (마운트 없이 debugfs 로)

기준 = `~/out/next/t70pro-ut-update-20261204-fix1.zip` 의 `rootfs.img` 안 `/var/lib/lxc/android/android-rootfs.img` (sha256 `97e15ca6…5c0e`, 12-03 빌드).

- 파일 목록(경로·종류와 권한·uid·gid): 1624 → 1626 줄. 차이는 정확히 두 줄.
  ```
  > /system/system_ext/bin/hw/securevideoblitd	100755	0	2000
  > /system/system_ext/etc/init/securevideoblitd.rc	100644	0	0
  ```
  (같은 폴더의 `android.hidl.allocator@1.0-service` 0755 0:2000, `hwservicemanager.rc` 0644 0:0 과 같은 꼴.) 목록 전체: `android/image-files-*.list`.
- 내용(파일마다 sha256, 심볼릭 링크는 대상):
  - **대조 이미지(같은 트리, 모듈 없이) ↔ 새 이미지**: 두 파일이 더해지고, 내용이 다른 것은 `system/build.prop`(빌드 시각)과 `system/etc/NOTICE.xml.gz`(모듈의 라이선스 문구) 둘뿐. → 이 변경이 이미지에 주는 영향은 이것이 전부.
  - **지금 이미지(12-03) ↔ 새 이미지**: 위 둘 말고 13개가 더 다름 — `system/apex/com.android.runtime.apex`, `system/bin/bootstrap/linker64`, `lib64/` 의 libbinder·libgui·libhwui·libinput·libinputflinger·libsensorservice, `lib/` 의 libbinder·libbinder_ndk·libgui·libinput·libinputflinger. 대조 이미지에서도 똑같이 다르므로 **이 변경과 무관**합니다.

### 12-03 이미지와 12-05 빌드가 13개 바이너리에서 다른 것 — 조사 결과

소스 커밋은 같습니다(reflog: `frameworks/native` `d50de47`, `bionic` `76da971`). 대조 이미지(모듈 없이)도 12-03 이미지와 똑같이 다르므로 이 변경과는 무관합니다.

12-05 01:45 에 두 이미지에서 13개를 꺼내(debugfs dump) 비교했습니다(ELF 12개 + apex 1개):
- 동적 심볼(readelf --dyn-syms 의 종류·바인딩·이름)과 NEEDED·SONAME: 12개 모두 차이 0줄.
- `.rodata`(상수·문자열): 11개가 바이트까지 같음. `lib64/libhwui.so` 만 420,808 바이트 중 166 바이트 다름.
- `.dynstr`: 11개 같음, `lib/libbinder_ndk.so` 만 30 바이트 다름(동적 심볼 이름 목록은 같음).
- `.text` 크기가 수십~수백 바이트씩 다르고(예: libinputflinger 64비트 0x2c2954 ↔ 0x2c2784), 그에 따라 `.data.rel.ro`·`.data` 의 주소 값이 밀림. `libsensorservice.so` 는 `.text` 크기와 네 구역이 모두 같고 문자열 3개(압축 구역)만 다름.
- `linker64` 의 읽을 수 있는 문자열 차이는 ThinLTO 가 붙이는 `.llvm.<해시>` 이름 100개와 Cortex-A53 에라타 썽크 이름 2개.
- `com.android.runtime.apex`: 매니페스트 같음, 안의 파일 21개 중 `bin/linker64` 하나만 다름(위와 같은 파일).

즉 인터페이스와 상수는 같고 코드 생성(ThinLTO 인라인·배치)만 다릅니다. 검토자도 13개 중 7개를 비교해 같은 결론(동적 심볼·문자열 같음, ThinLTO 해시와 에라타 썽크만 다름)을 냈습니다. 기능 차이로 볼 근거는 없지만, 이 tarball 을 다음 이미지에 쓰면 그 13개 파일의 바이트는 바뀝니다. `~/out/halium-svb` 는 다음 이미지를 만들 때까지만 둡니다.

## init·SELinux 쪽 점검 (정적)

대상: `service/android/securevideoblitd.rc` — `class main`, `user system`, `group system graphics`, `capabilities SYS_NICE`, `disabled`, `task_profiles ServiceCapacityLow`, `on property:sys.securevideoblit.enable=1/0` → `start`/`stop`.

| 무엇 | 근거 | 판정 |
|---|---|---|
| rc 문법·사용자·그룹·권한 이름·속성 | 빌드의 `host_init_verifier` 를 제품의 passwd·property_contexts 로 직접 실행 → 종료값 0. 일부러 틀린 rc(없는 사용자, 없는 capability)는 종료값 1 로 잡힘. 전체 빌드에서도 같은 검사를 거쳐 설치됨 | 통과 |
| init 이 `/system_ext/etc/init` 을 읽나 | 이미지의 `/system_ext` → `/system/system_ext` 링크. 지금 이미지의 `hwservicemanager.rc` 가 같은 폴더에서 읽혀 태블릿에서 돌고 있음 | 같은 길 |
| 도메인(seclabel) 없이 서비스 시작 | Halium 패치 `system/core/0001`: 1단계 init 이 `selinux_setup` 을 건너뛰고, `service.cpp` 의 `ComputeContextFromExecutable`·`setexeccon` 이 빠져 있음. rc 에 `seclabel` 이 없어도 됨. 새 파일에 file_contexts 항목이 없는 것도 같은 이유로 무관 | 해당 없음 |
| 호스트가 `sys.securevideoblit.*` 를 씀 | 같은 패치가 `property_service.cpp` 의 MAC 검사를 `return true` 로 바꾸고 소켓의 source context 읽기를 뺌. `sys.` 는 형 없는 `system_prop`. 포트의 `device-hacks` 가 이미 호스트에서 `setprop wifi.interface …` 를 같은 소켓으로 씀 | 같은 길 |
| `servicemanager` 등록 | Halium 패치 `frameworks/native/0005`: `Access` 의 검사가 모두 `true`. 인터페이스가 `unstable` 이고 system_ext 에서 빌드돼 VINTF 안정성이 아님 → `meetsDeclarationRequirements()` 가 선언 없이 통과(`Stability::requiresVintfDeclaration` 거짓) | 통과(읽어서) |
| `capabilities SYS_NICE` | 컨테이너 설정의 `lxc.cap.drop = mac_admin mac_override` 뿐. 지금 이미지에서 `android.system.suspend-service.rc`(BLOCK_SUSPEND)가 같은 방식으로 돎 | 같은 길 |
| `task_profiles` | 실패해도 `failed to set task profiles` 기록만(`service.cpp:568-579`). `servicemanager`·`hwservicemanager` 가 이미 씀 | 무해 |
| 장치 노드 | 호스트 udev(`70-mtk-common.rules`): `mtk_mdp`·`mdp_sync` system:system 0660, `dma_heap/mtk_svp_region-aligned` 등 system:system 0444 → `user system` 으로 열림. `/dev/binder` 0666 | 규칙상 맞음 |
| 벤더 라이브러리 싣기(sphal) | `/vendor/lib64/libdpframework.so` 는 `mt6789/` 로 가는 링크(순정 색인). sphal 의 검색 경로 `/vendor/${LIB}`, 허용 경로가 `/vendor/${LIB}` 아래 전부 → 찾음. NEEDED 24개 중 LLNDK 가 아닌 것(libutils, libcutils, libhidlbase, libhidlmemory, libion, libhardware, **libutilscallstack**, libc++ 와 MTK 것들)은 `/vendor/lib64` 의 사본으로 풀려야 함 | **기기에서만** |

README "보안 모델" 과의 대조: 서비스는 `disabled` 로 들어가고(스위치 없이는 안 뜸), 떠도 `sys.securevideoblit.allow_uids` 가 비면 모든 호출을 거절. 둘 다 호스트의 `t70pro-kms-planes.service`(K 구성 + `kms-planes on`)만 씁니다. H 구성에서는 이미지에 파일 둘이 더 있을 뿐 아무것도 실행되지 않습니다. 컨테이너에 SELinux 가 없으므로 README 가 적은 정책 항목(MDP 장치·힙·servicemanager add)은 지금 구성에서는 필요 없고, uid 목록과 파일 권한이 유일한 문턱입니다.

## 기기에서만 알 수 있는 것

1. `setprop sys.securevideoblit.enable 1` 뒤 `getprop init.svc.securevideoblitd` 가 `running` 인지(`kms-planes start` 가 이것을 기다림). `restarting` 이면 logcat 의 `securevideoblitd` 줄.
2. `no blitter: dlopen libdpframework.so: …` 가 없는지 — sphal 네임스페이스에서 벤더 라이브러리와 그 의존(특히 `libutilscallstack.so`, `libhidlbase.so`)이 풀리는지. 같은 트리의 Waydroid 쪽은 A14 벤더에서 이 문제로 sphal 에 시스템 라이브러리를 더 열어 준 적이 있음(`system/linkerconfig` 의 Waydroid 패치). 이 기기의 벤더는 A16 이라 벤더 사본이 있을 것으로 보지만 확인된 것은 아님.
3. build id 검사 통과(`blitter libdpframework.so (build id cfe5a3ea…)`), 보호 힙 `mtk_svp_region-aligned (present)`, `registered`.
4. 호스트 `gbinder` 가 서비스를 찾는지(`svb-tool` 의 첫 왕복), 호출자 uid 가 목록의 값으로 보이는지.
5. `capabilities SYS_NICE` 로 뜬 뒤 MDP·보안 GCE 가 `system` uid 를 받아 주는지(순정에서는 HWC 가 같은 uid·그룹).
6. `enable 0` 으로 실제로 멈추는지, H 구성에서 `init.svc.securevideoblitd` 가 비어 있거나 `stopped` 인지.

## 남은 것 / 넘길 것

- **Waydroid 제품에서의 Soong 분석**: `host/build-halium.sh` 가 실제 트리에서 한 번 돌면 `vendor/securevideoblit` 이 남고, Waydroid 빌드도 그 `Android.bp` 를 읽습니다. 의존은 libbinder_ndk·liblog·libvndksupport 뿐이라 문제없을 것으로 보지만 돌려 보지 않았습니다. Waydroid 세션에 알릴 것.
- **실제 트리의 `out/`**: 이번 빌드의 중간물은 사본과 함께 지웠습니다. 실제 트리에서 `host/build-halium.sh` 를 처음 돌리면 다시 약 1시간 45분. 그동안은 `~/out/halium-svb/halium_halium_arm64.tar.xz` 를 쓰면 됩니다(고정 커밋에서 그 스크립트로 만든 것).
- 12-03 이미지와의 13개 차이(위).
- 핀·푸시·병합은 하지 않았습니다.

## 빌더에 남긴 것 / 지운 것

- 남김: `~/out/halium-svb/`(tarball 154MB, 리커버리 램디스크 14MB), `~/src/wt/port-svb-android`(가지 `svb-android`, 고유 커밋 없음), 이 폴더의 `android/`(목록·비교 결과·쓴 스크립트 `ns.sh`·`m.sh`·`imgls.py`·`imghash.sh`·로그 발췌).
- 지움: `~/src/wt/halium-16-svb`(트리 사본, 빌드 출력 포함), `~/scratch/halium-svb`, `~/logs/halium-svb-*.log`.
- 건드리지 않음: `~/halium-16`(Waydroid 세션이 쓰는 중), `~/src/wt/secure-video-blit`, `~/.cache/t70pro/private-sources`(읽기만), `port-svb-host`.


## 검토 지적 고침 (12-05 01:30~02:00)

가지 `svb-android` 를 `halium-16.0-next`(`9ceabae`) 위로 다시 얹고, 고친 것을 세 커밋에 접어 넣었습니다(푸시 없음). 끝 = `2fff33a`.
- `a4068c8` secure-video-blit: its package and service from the private source
- `56db6bd` kms-planes: start fails unless the blitter service stays running
- `2fff33a` tests: kms-planes-test, the mode K planes switch offline

| 지적 | 고친 것 | 확인 |
|---|---|---|
| (major) `running` 한 번 읽고 통과 | `kms-planes`: 처음 running 을 본 뒤 2초(`service_settle`) 지나 다시 읽어 상태가 running 이고 `init.svc_debug_pid.securevideoblitd` 가 같아야 통과. `service_wait` 5→15초(init 재시작 간격 5초보다 김). 실패하면 `setprop sys.securevideoblit.enable 0` 으로 되돌림. 실패 문구 3종(서비스 없음 / is <state> / does not stay up). `properties_up` 120 + 15 + 2 < `TimeoutStartSec=150` | `tests/kms-planes-test.sh` 112개 통과. 새 경우: 조금 뒤 running, running→restarting, 읽을 때마다 다른 pid, 한 번 죽고 다시 떠서 유지 |
| (major) 실제 트리에 `vendor/securevideoblit` 이 남아 Waydroid 빌드가 그 Android.bp 를 읽음 | 디렉터리를 옮기지 않고 Soong 의 찾기 규칙을 씀: `host/build-halium.sh` 가 끝날 때마다(EXIT trap) `vendor/securevideoblit/.find-ignore` 를 두고 자기 빌드 직전에만 지움. `waydroid/build-images.sh` 도 시작할 때 같은 파일을 씀(죽은 실행 대비, 3줄). → Waydroid 제품은 그 Android.bp 를 아예 못 봄 | 실제 트리의 soong_ui 를 네임스페이스 안 `vendor/` 오버레이(실제 트리 안 건드림)와 scratch OUT_DIR 로 돌려 `Android.bp.list` 확인: 숨김 0/14133, 보임 1/14134, 다시 숨김 0/14133. 빈 트리로 스크립트를 돌려 실패 종료 뒤 `.find-ignore` 있음, 빌드 단계에서는 없음 확인 |
| (minor) has_pin 은 아무 가지나, pin 은 main 만 | `pin` 에 가지 없는 꼴 추가: `git init` + 커밋 해시로 fetch. securevideoblit 은 그 꼴 | scratch 에서 pin 두 번(두 번째는 `.find-ignore` 있는 상태), main 이 없고 다른 가지에만 커밋이 있는 거울에서도 성공 |
| (minor) git 실패가 모두 "no commit" | `has_pin` 이 세 경우를 가름: 거울 없음 / git 이 못 읽음(git 의 문구 그대로 + 한 줄) / 커밋 없음 | 각 경우 실행: 없는 폴더, git 아닌 폴더, root 소유 사본(`detected dubious ownership` 이 그대로 보임), 빈 저장소 |
| (minor) 맥에서 인자 없이 fetch | 첫 줄에 `mirror directory: …`. 인자도 `T70_PRIVATE_SOURCES` 도 없고 기본 폴더가 없으면 종료값 2 로 거절. `git init --bare -b main` | 맥에서 인자 없이 → 거절, `~/.cache/t70pro` 안 생김. 맥에서 scratch 거울로 실제 fetch(Gitea 읽기만) → 빌더에서 check 통과, HEAD = refs/heads/main, 소유 uid 501 |
| (minor) 가지·작업 트리 중복 | 못 지움: 이 고침이 이 가지에 있습니다. 이제 `svb-android` 가 `svb-host`(`afe0680`)의 내용을 다 담고 `halium-16.0-next` 위에 있으므로, 가져갈 것은 `svb-android` 하나이고 `svb-host` 를 지우는 쪽이 맞습니다(그쪽 가지에 새 커밋이 생겼다면 그것만 이 위로) | — |
| (minor) 컨테이너 재시작 | 유닛에 `PartOf=lxc-android-config.service`. 기기 확인용 `android/device-round-container-restart.sh` (컨테이너를 재시작하므로 맨 마지막에, 끝나고 태블릿 재시작) | 테스트가 유닛 줄을 확인. 실제 전파는 기기에서만 |

못 한 것:
- 고친 `host/build-halium.sh` 로 전체 빌드를 다시 돌리지 못했습니다. `~/halium-16` 은 01:32 부터 Waydroid 세션이 sync → build 중(Waydroid 배치)이고, 디스크 여유가 28GB 라 사본(out 47GB)도 못 만듭니다. 빌드 줄(`m CUSTOM_MODULES=securevideoblitd systemimage recoveryramdisk`)과 이미지 검사는 그대로이고, 바뀐 것은 pin 방식과 `.find-ignore` 뿐이며 둘 다 위처럼 따로 확인했습니다.
- `tests/switches` 는 43개 중 1개 실패(`test_text_rules`, 스위치 표 설명글의 `were`). `halium-16.0-next` 에서도 똑같이 실패하므로 이 가지와 무관. 고치지 않았습니다.
- Waydroid 세션에 알릴 것: (1) `host/build-halium.sh` 가 실제 트리에서 처음 돌면 `vendor/securevideoblit` 이 생기고 `.find-ignore` 로 가려져 있음. (2) 그 세션 가지(`t70pro-waydroid-mesa`)의 `build-images.sh` 에는 3줄 가드가 아직 없음 — `build-halium.sh` 가 정상·실패 종료 때는 스스로 가리므로 SIGKILL 된 경우만 해당. 병합되면 들어감(그쪽 변경 구역과 겹치지 않음).

기기에서만 알 수 있는 것(추가):
- `init.svc_debug_pid.securevideoblitd` 를 호스트 getprop 이 읽는지(못 읽어 빈 값이면 pid 비교는 빠지고 2초 뒤 running 재확인만 남음 — 5초 간격 재시작은 그래도 걸러짐).
- 실패한 start 의 `setprop … enable 0` 뒤 `init.svc.securevideoblitd` 가 stopped 가 되는지.
- `sudo sh device-round-container-restart.sh` 결과(PartOf 전파, 재시작 뒤 속성이 다시 서는지, 옛 `/dev/socket/property_service` 가 남아 start 가 너무 일찍 setprop 하지 않는지).
