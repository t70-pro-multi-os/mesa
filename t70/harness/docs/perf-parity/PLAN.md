# Mesa 성능을 블롭 이상으로 — 판정 방법과 작업 계획

2026-12-02. 다섯 보고(이 파일과 같은 폴더의 `bench.md`, `gl.md`, `vk.md`, `kernel.md`, `compositor.md`)를 하나로 합친 계획입니다.
이 계획을 쓰면서 아무것도 빌드하거나 실행하지 않았고 태블릿은 건드리지 않았습니다. 숫자는 모두 보고와 소스에 있던 것이며 새로 지어낸 숫자는 없습니다. 기기에서만 알 수 있는 것은 "기기 확인"이라고 적었습니다.

표시
- `[source]` 코드에서 읽음(파일:줄). "다시 읽음"이 붙은 것은 이 계획을 쓰면서 그 줄을 한 번 더 확인한 것입니다.
- `[doc]` 앞선 문서나 기기 기록에서 옴.
- `[guess]` 추정. 효과의 크기를 말하는 숫자는 거의 모두 이쪽입니다.

경로 줄임 (빌더 = `orb -m builder -u builder`)
- `PORT` = 빌더 `~/ubuntu-touch-t70pro` (가지 `halium-16.0`, `0b0199d`)
- `PF` = `PORT/kleaf/kernel-6.12/drivers/gpu/drm/panfrost`, `SCHED` = `PORT/kleaf/kernel-6.12/drivers/gpu/drm/scheduler`, `K612` = `PORT/kleaf/kernel-6.12`
- `KDM` = `PORT/kleaf/kernel_device_modules-6.12`, `GED` = `KDM/drivers/gpu/mediatek/ged`, `GF` = `KDM/drivers/gpu/mediatek/gpufreq/v2`, `V1` = `KDM/drivers/gpu/drm/mediatek/mediatek_v2/v1`
- `KB` = `PORT/kleaf/vendor/mediatek/kernel_modules/gpu/gpu_mali/mali_avalon/a16w_jm/drivers/gpu/arm/midgard` (kbase r54p0)
- `MESA` = 빌더 `~/src/wt/mesa-feat/base` (`panvk-v9`, `f68fa3c`: 지금 K 이미지의 PanVK). `T` = 빌더 `~/src/wt/mesa-feat/wt/jm-query-core` (`feat/queries`; gl 보고는 `278f599bfd4`, vk 보고는 `c123acc4dcd` 에서 읽음). Mesa 경로에 머리말이 없으면 `T` 기준입니다.
- `MIR2`, `QTMIR`, `LOMIRI`, `LSC`, `MA2`, `HYB`, `M2P` = 이 폴더의 `src/` 아래, 포트가 고정한 판을 받은 것(compositor 보고가 읽은 것). bench·kernel 보고는 빌더의 `~/src/mir`, `~/src/qtmir` (고정 판이 아님)를 읽었습니다.
- `DVFS` = `…/scratchpad/k-panfrost-dvfs.md`, `PARITY` = `…/scratchpad/blob/PARITY-TICKETS.md`, `UIAUDIT` = `…/scratchpad/k-ui-audit/RAW.json` (`…/scratchpad` = 이 문서를 쓴 맥 세션(`cbb5138b-3f05-4c76-9992-ee878d055518`)의 임시 작업 폴더, `/private/tmp/claude-501/` 아래)

---

## 0. 한 장 요약

1. **지금 비교할 숫자가 없습니다.** K 는 390 MHz 고정이던 부팅 한 번(kmscube 37 fps, glmark2-es2-drm 230)뿐이고 블롭 기준값은 한 번도 재지 않았습니다 [doc]. 그 두 K 숫자는 창 크기와 수직 동기 여부가 기록에 없어(`PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost-test:120-126` [source], 다시 읽음) 무엇과도 비교할 수 없습니다.
2. **판정은 회차 한 번(H 부팅 뒤 K 부팅)으로 합니다.** 같은 프로그램, 같은 명령줄을 양쪽에서 돌리고 부팅의 세션 환경만 다릅니다. 화면 밖에서 그리는 다섯 항목(W1~W4, W7 앞부분)이 처리 속도를, 화면에 보이는 세 항목(W5~W7)이 빠진 프레임을 잽니다.
3. **양쪽은 지금 최고 클록부터 다릅니다.** 블롭 표의 맨 위는 MT6789 에서 1003 MHz(`GF/gpufreq_mt6789.c:3203-3214`), panfrost 기본 상한은 921 MHz(`PF/panfrost_mt6789.c:797`, 다시 읽음) [source]. 그래서 조건을 나눕니다: **A "낸 그대로"**(소유자 요구의 판정), **B "같은 클록 921 MHz"**(드라이버 자체의 값), 선택으로 **C "같은 최고 클록"**. A 의 모든 줄에는 "상한 다름"이 적힙니다.
4. **규칙**: 항목마다 모드별 5회, K/H 비율의 한쪽 95% 아래 한계가 0.98 이상이면 통과, 위 한계가 0.98 미만이면 탈락, 그 사이는 미정(반복을 늘림). 빠진 프레임 항목은 따로(1.7). 0.98, 5회, 25 ms, 75 fps 는 제안이고 소유자 확인이 필요합니다.
5. **소스만으로 정당한 변경(화면 먼저)**: K-01 GPU 클록 하한(S), C-01 화면 넘김 기다림 고치기(M), C-03 클라이언트 버퍼를 다 그릴 때까지 붙잡기(M). 뒤의 둘은 스위치 뒤에 넣어 회차에서 켬·끔을 비교합니다.
6. **첫 숫자가 갈라 줄 큰 것**: K-02(상한을 1003 MHz 로), K-03(DRAM 단계), GL 을 어느 Mesa 로 낼지(GL-P8), 잡 겹치기(K-05 = VK-07).
7. **회차의 첫 위험**: 실기에서 한 번도 돌려 보지 않았거나 기록으로 확인하지 못한 것이 다섯입니다. libhybris 위의 glmark2, 감싸개 ICD 를 거친 vkmark, K 의 Lomiri 가 클라이언트에 GPU 버퍼를 주는지(첫 K 부팅의 로그로는 알 수 없었음 [doc: UIAUDIT UL-10]), 실기에서 처음 도는 PanVK v9 [doc: `…/scratchpad/panvk/REPORT.md` 머리말, PARITY 4.1-8], 실기에서 처음 도는 panfrost 클록 조절 [doc: DVFS 머리말]. 도구가 결과마다 렌더러 이름을 적고 소프트웨어 렌더러 결과는 버립니다.

---

## 1. 판정 방법

### 1.1 원칙

- 한 회차 = 이미지 한 번 설치(리커버리 `adb sideload`), 부팅 A(H, 평소 부팅) → `sudo t70pro-gpu-mode panfrost-once` → 부팅 B(K). 재시작과 슬롯은 소유자가 합니다. 도구는 태블릿을 재시작하지 않습니다.
- 양쪽에서 **같은 실행 파일, 같은 명령줄**. 모드 차이는 그 부팅의 사용자 세션 환경에서만 옵니다: H 는 libhybris 미리 싣기와 경로(`PORT/overlay/system/etc/environment.d/hybris-ld-path.conf:10`), K 는 Mesa 의 EGL 파일과 PanVK 목록(`PORT/overlay/system/usr/share/t70pro/gfx-mode-kms.env:39`, `gfx-mode-kms-vulkan.env:13-15`) [source].
- **크기, 수직 동기, GPU 주파수 상한이 다른 두 결과는 비교하지 않습니다.** 비교 도구(B10)는 양쪽 기록의 크기나 프레임 끝내는 방식이 다르면 비율을 내지 않습니다. 주파수 상한이 다른 비교는 조건 A 하나뿐이고, 그 줄마다 "상한 다름: H ○ MHz / K ○ MHz"와 실제로 머문 주파수를 같이 적습니다.
- 모든 단계가 자기 폴더에 기록을 남기고 단계 앞뒤로 `PROGRESS` 에 한 줄씩 쓴 뒤 `sync -f` 합니다. 파일은 한 번 쓰고 다시 고치지 않습니다(이 태블릿은 갑작스런 재시작 직전 15초에 쓴 파일이 깨진 적이 있음 [doc: 기억 기록]).
- 결과마다 렌더러 이름(`GL_RENDERER` 또는 Vulkan 장치 이름)을 적고, llvmpipe·lavapipe·SwiftShader 이거나 기대한 GPU 가 아니면 그 단계는 무효입니다.

### 1.2 시험 항목

| 기호 | 무엇을 재나 | 명령(양쪽 같음) | 수직 동기 | 크기 | 쓰임 |
|---|---|---|---|---|---|
| W1 | GLES 처리 속도, 장면 약 33개 [guess] | `glmark2-es2-wayland --off-screen -s 2240x1400 --results fps:cpu:shader --results-file F -b :duration=5` | 없음(프레임버퍼 객체에 그리고 `glFinish`) | 2240x1400, 한 번은 800x600 | 판정 |
| W2 | 셸이 하는 일 모양의 GLES 부하(창 시스템 없이) | `fbo-bench --size 2240x1400 --seconds 4 --json F` | 없음 | 2240x1400 | 판정 |
| W3 | Vulkan 처리 속도 | `vkmark --winsys headless -s 2240x1400 -p mailbox` | 없음(present 가 그림을 놓아주기만 함: `MESA/src/vulkan/wsi/wsi_common_headless.c:51-54,432-446` [source]) | 2240x1400, 한 번은 800x600 | 판정(H 쪽은 감싸개 ICD 포함) |
| W4 | Qt Quick 장면 그래프, 화면 밖 | `qsg-bench --offscreen --size 1280x800 --dpr 1.75 --frames 600 --scene S.qml --json F` | 없음(프레임마다 정확히 16.667 ms 씩 가는 애니메이션, `glFinish`) | 논리 1280x800 × 1.75 = 2240x1400 | 판정 |
| W5 | 같은 장면을 전체 화면 창으로 | `qsg-bench --window --seconds 20 --scene S.qml --json F` | 있음 | 패널 전체(버퍼 크기 × 배율을 기록) | 빠진 프레임 판정 |
| W6 | Lomiri 자신의 프레임(앱 열기·닫기 5번, 허락 시 쓸기) | `lomiri-app-launch` / `lomiri-app-stop` | 있음 | 패널 | 빠진 프레임 판정 |
| W7 | WebGL: 페이지 안에서 프레임버퍼 객체 반복을 재고, 20초 애니메이션 프레임을 셈 | `lomiri-url-dispatcher http://127.0.0.1:8377/bench.html` | 앞부분 없음, 뒷부분 있음 | 2240x1400 프레임버퍼 | 렌더러 이름을 보고 읽음 |
| K1 | K 만의 추세(kmscube, glmark2-es2-drm, vkmark kms, vkcube display) | 지금의 `gpu-panfrost-test` + 화면 밖 한 줄 | 섞임 | 기록함 | 판정 아님. K 끼리만 |

근거와 주의
- W1: 꾸러미는 보관소에 있고 이미지에는 없음(`PORT/host/build-rootfs.sh:82-91` 에 `glmark2-es2-drm` 만, 다시 읽음; rootfs 목록에 `glmark2-es2-wayland` 없음, 보관소 목록에 있음, 다시 확인) [source]. `--off-screen` 은 프레임버퍼 객체에 그리고 `glFinish` 로 끝냄(glmark2 2023.01 `src/canvas-generic.cpp` `update()`) [source: bench]. `-b :duration=5` 만으로 기본 장면 전체가 도는지는 가상 연습에서 확인 [guess].
- W3: H 의 Vulkan 은 블롭 위의 감싸개 ICD 입니다(`PORT/README.md:89-92` [source: vk]). 그러니 H 숫자는 "블롭 + 감싸개"입니다. 감싸개가 Mesa 창 시스템 코드의 소프트웨어 방식이면 그림 버퍼 배치가 PanVK 와 달라 큰 크기에서 기울 수 있어(`wsi_common_headless.c:523-540` [source]) 800x600 도 한 번 돌립니다. 크기에 따라 벌어지는 차이는 드라이버가 아니라 그림 버퍼 쪽입니다.
- W4·W5: `qmlbench` 는 보관소에 없음(다시 확인) [source]. 그래서 작은 실행기를 직접 만듭니다.
- W6: Mir 의 합성기 보고 기능은 어느 모드에서도 Lomiri 를 재지 못합니다. qtmir 가 그 함수를 부르지 않습니다(빌더 `~/src/qtmir/src` 에 호출 없음; Mir 자신의 합성기만 부름 `~/src/mir/src/server/compositor/default_display_buffer_compositor.cpp:60,134,150`) [source: bench, 고정 판이 아닌 checkout]. Qt 의 프레임 시간 줄이나 qtmir 에 넣는 작은 통계(B8)로 잽니다. DSI 인터럽트 수는 프레임 수가 아닙니다 [doc: UIAUDIT].
- W7: H 에서 Chromium 은 렌더 노드가 없어 소프트웨어 GL 일 가능성이 큽니다 [doc: 기억 기록]. 그러면 "블롭이 쓰이지 않는 경로"라고 표시하고 통과 수에 넣지 않습니다.
- W5·W6 은 표시 경로가 모드마다 구조부터 다릅니다(H: Lomiri → 시스템 합성기 → 안드로이드 합성기, K: Lomiri 가 직접 화면 넘김). 그 차이는 "사용자가 보는 것"의 일부라 그대로 잽니다. 크기·수직 동기는 같습니다.

### 1.3 조건 (GPU 주파수)

| 조건 | H | K | 무엇의 답인가 |
|---|---|---|---|
| A 낸 그대로 | 기본 조절(표 맨 위 1003 MHz, MT6789T 면 1100 MHz) | 이미지 기본(상한 921 MHz, K-01 이 들어가면 하한 = 상한) | 소유자가 받는 것. **판정**. 줄마다 "상한 다름" 표시 |
| B 같은 클록 | 921 MHz 고정 | 921 MHz 고정 | 드라이버 자체의 값. CPU 하한 최고, DRAM 최고를 양쪽에 같이 겁니다 |
| C 같은 최고 클록(선택) | 표 맨 위 고정 | 같은 주파수 고정 | K 가 경계 위 점검을 통과했을 때만. "상한을 풀면 통과하는가" |

- 두 표 [source]: 블롭 45점 1100…390 MHz(`GF/include/gpufreq_mt6789.h:280-325`), MT6789 는 7번부터(1003 MHz, 38점, 921 MHz 는 작업 번호 6), MT6789T 는 0번부터(`GF/gpufreq_mt6789.c:3203-3214,3320-3328`). panfrost 12점 390…1003 MHz(MT6789T 면 14점, `KDM/arch/arm64/boot/dts/mediatek/mt6789.dts:4047-4113`). panfrost 의 모든 점은 블롭 표에도 있어 양쪽을 같은 점에 고정할 수 있습니다.
- 클록에 묶인 부하라면 K 는 드라이버 차이 이전에 921/1003 = 0.918, 곧 8.2% 뒤에서 시작합니다 [source 의 두 값에서 계산].
- `perf-max on` 은 같은 조건이 아닙니다. H 를 맨 위 점에, K 를 자기 상한에 둡니다(`PORT/overlay/system/usr/libexec/t70pro/perf-max:71-79`, 다시 읽음) [source]. 회차에서 쓰지 않습니다.
- A 와 B 를 같이 읽는 법: B 통과·A 탈락이면 드라이버가 아니라 클록·DRAM·CPU 배치가 모자란 것, B 탈락이면 드라이버 일이 남은 것입니다.

읽기와 고정 (명령은 기기에서 돌려 본 적 없음. 모두 [source] 의 파일 형식에서 옮김)

```sh
# H 읽기: /proc/gpufreqv2/gpu_working_opp_table, gpufreq_status(단계 앞뒤에만), limit_table
#         /sys/kernel/ged/hal/current_freqency("번호 kHz"), gpu_utilization, gpu_sum_loading, opp_logs
# H 고정(921 MHz): 번호를 표에서 찾아 하한 = 상한
idx=$(awk -v f=921000 '$3+0==f {gsub(/[^0-9]/,"",$1); print $1+0; exit}' /proc/gpufreqv2/gpu_working_opp_table)
echo $idx > /sys/kernel/ged/hal/custom_boost_gpu_freq ; echo $idx > /sys/kernel/ged/hal/custom_upbound_gpu_freq
#   풀기: 999 와 0.  둘째 길: echo $idx > /proc/gpufreqv2/fix_target_opp_index (풀기 -1; 조절 자체가 꺼짐)
# K 읽기: /sys/class/devfreq/13000000.gpu/{available_frequencies,cur_freq,min_freq,max_freq,governor,trans_stat}
#         /sys/module/panfrost/parameters/devfreq_max_mhz ; profiling=1 뒤 /proc/<pid>/fdinfo 의 drm-engine-*
# K 고정: echo 921000000 > /sys/class/devfreq/13000000.gpu/min_freq   (풀기: 시작 때 읽어 둔 값으로)
# K 를 1003 MHz 로(경계 위 점검 통과 뒤에만): echo 1003 > /sys/module/panfrost/parameters/devfreq_max_mhz 먼저
```

- 근거 [source]: `GF/gpufreq_debug.c:62-170,285-296,588-643,1378-1395`; `GED/src/ged_hal.c:79-132,163-193,289-333,349-364`; 번호 0 이 맨 위 `GED/src/ged_dvfs.c:3579-3601,3615-3637`; 열·배터리 제한은 GED 의 한계보다 위에서 계속 듦 `GF/gpuppm.c:57-96`; `PF/panfrost_devfreq.c:20-81`; `PF/panfrost_drv.c:553-561,692-720`.
- 고정할 때마다 되읽어 기록하고, 다르면 그 단계는 무효입니다. 매개변수는 `t70pro-gpu-mode gpu-max` 가 아니라 직접 씁니다(그 명령은 다음 부팅용으로 저장도 함: `PORT/overlay/system/usr/bin/t70pro-gpu-mode:86-93` [source: bench]).
- K 에서 커널 로그에 `MFGPLL is at` 이나 `divided down` 이 나오면 안전점(100~230 MHz)이고 그 부팅의 뒤 단계는 모두 무효입니다 [doc: DVFS 2·3절].
- 부하 값은 두 모드에서 뜻이 다릅니다(GED: 켜져 있던 시간 비율, panfrost: 잡 자리별 시간). 여유를 읽는 데만 쓰고 판정에 쓰지 않습니다.

### 1.4 그 밖의 같은 조건

- **CPU**: 셸에서 띄운 프로그램은 repowerd 의 올림을 못 받아 작은 코어에서 돕니다. repowerd 는 Lomiri·합성기·앞에 있는 앱에 `uclamp.min` 40% 를 줍니다(`PORT/overlay/system/etc/deviceinfo/devices/T70Pro.yaml:51-64`) [source]. 그래서 모든 벤치마크에 양쪽 똑같이 `uclampset -m 410` 을 겁니다. 조건 B 에서는 두 정책의 `scaling_min_freq` 를 최고로 올립니다(`perf-max:64-69`). 펌웨어가 리눅스 모르게 CPU 를 누르는 것은 `/sys/kernel/thermal/cpu_info`, `is_cpu_limit` 로만 보입니다(`KDM/drivers/thermal/mediatek/thermal_interface.c:1089-1110,1189-1235,2324-2331`) [source]. 초당 기록에 넣습니다.
- **DRAM**: 조건 A 는 그대로 둡니다(블롭은 올리고 panfrost 는 요청이 없음: 그것이 받는 것). 조건 B 는 양쪽 다 최고 단계(`/sys/class/devfreq/mtk-dvfsrc-devfreq/userspace/set_freq`, `perf-max:81-89`) [source]. 조건 B 는 열 데몬이 돌고 CPU 목표 온도가 걸려 있을 때만 시작합니다(`perf-max:38-57` 의 가드와 같음).
- **열**: 1초마다 모든 열 구역(`soc_max`, `cpu_little1-4`, `cpu_big1-4`, `gpu1`, `gpu2`, `soc1`, `soc2`, `ap_ntc`, `pmic6366_*`: `mt6789.dts:890-1168`), 배터리 온도·전류, 모든 냉각 장치 상태, `is_gpu_limit`, `dram_data_rate`. 반복 앞에서 `gpu2` 와 가장 뜨거운 CPU 구역이 시작 온도 + 3 ℃ 로 돌아올 때까지 최대 180초 기다립니다. GPU 열 제한은 양쪽 다 `gpu2` 85 ℃ 에서 시작합니다(`mt6789.dts:1008-1036`) [source]. 부팅 B 는 부팅 A 의 시작 온도(±3 ℃)를 기다린 뒤 시작합니다. 배터리 80% 이상, 케이블 연결(블롭에는 배터리 쪽 GPU 제한이 있고 panfrost 에는 없음: `GF/gpuppm.c:78-87`).
- **배경**: Waydroid 세션, 재생, 내려받기는 소유자가 멈춥니다. 단계 앞에서 CPU 사용이 5초 동안 10% 아래가 될 때까지 최대 60초 기다리고, 안 되면 "시끄러움" 표시를 달고 돌립니다. 화면은 repowerd 에 켜 두기 요청을 붙잡아 둡니다(`com.canonical.Unity.Screen.keepDisplayOn`: 빌더 `~/src/repowerd/src/adapters/unity_screen_service.cpp:79-94,478-484`) [source].
- **예열과 반복**: 조건마다 항목당 예열 한 번(버림). 5회 측정은 **돌아가며** 합니다(모든 항목의 1회째, 그다음 모든 항목의 2회째…). 그래야 5개 값의 흩어짐에 그 세션의 흐름(열, 메모리)이 들어갑니다.
- **무효(최대 두 번 다시)**: 렌더러가 틀림 / 고정 주파수가 안 지켜짐 / 냉각 상태가 0 보다 큼 또는 제한 표시가 섬 / 커널 로그에 GPU 오류·잡 시간 초과·안전점 / 프로세스가 멈춤 상태 / (화면 항목만) glmark2 가 교환 간격을 못 정했다고 함.

### 1.5 기록

```
/var/log/t70pro-gpu/bench/<회차>/{h,k}-<부팅 id>/NNN-<조건>-<항목>-r<n>/
    cmd  env  stdout.txt  result.json  sampler.csv  kernel.txt  conditions-before.txt  conditions-after.txt  rc
/var/log/t70pro-gpu/bench/<회차>/{h,k}-<부팅 id>/PROGRESS      단계 앞뒤 한 줄씩, 줄마다 sync -f
/var/log/t70pro-gpu/bench/current                              부팅 B 가 같은 회차에 붙도록
```

- 모든 단계는 `timeout -k 5 <한도>` 아래에서 돕니다(지금의 `gpu-panfrost-test` 가 쓰는 방식). 안 끝난 단계는 실패로 적고 다음으로 갑니다.
- 실행은 임시 systemd 단위(`systemd-run --unit=gpu-bench …`)라 USB 연결이 끊겨도 죽지 않습니다. `--resume` 은 `PROGRESS` 의 마지막 끝난 단계 다음부터 잇습니다.
- 커널 로그: K 는 이미 있는 `t70pro-kms-kernel-log` 서비스(`PORT/overlay/system/usr/libexec/t70pro/kms-kernel-log:3-15`), H 는 실행기가 `dmesg -w` 를 회차 폴더로 5초마다 내려씁니다 [source: bench].
- 부팅 B 는 부팅 A 의 계획 파일 검사합이 같을 때만 시작하고, 크기·장면 목록·고정 주파수·시작 온도를 부팅 A 기록에서 읽습니다.
- 글자 파일뿐이라 두 부팅을 합쳐 몇 MB [guess]. 가져오기 전에 크기를 말하고 허락을 받습니다.

### 1.6 회차 순서 (단계 하나가 기록 폴더 하나)

이름: 부팅 A 의 단계는 가0~가9, 부팅 B 의 단계는 나0~나9, 나7 안의 켬·끔 비교는 "비교 1~10"입니다. `B1`~`B12` 는 2절의 도구 이름이고, 조건 A·B·C 와도 다른 것입니다.

회차 전: 이미지 설치(2절의 도구가 들어 있음), Waydroid 세션 멈춤, 배터리 80% 이상·케이블 연결, 태블릿을 딱딱한 바닥에 펴 둠, 밝기 고정. `sudo /usr/libexec/t70pro/gpu-bench arm`(Lomiri 프레임 줄을 켜는 스위치를 씀) 뒤 소유자가 재시작하고 잠금을 풀어 둡니다.

**부팅 A — H** : `sudo systemd-run --unit=gpu-bench /usr/libexec/t70pro/gpu-bench run`

| 단계 | 하는 일 | 남는 것 | 시간 [guess: bench] |
|---|---|---|---|
| 가0 | 현황 기록: 모드, 커널, 꾸러미 판, `eglinfo -B`, `vulkaninfo --summary`, 두 동작점 표, `gpufreq_status`(칩 등급 `SegmentID`), `limit_table`, `dcs_mode`, `core_mask`, 열 데몬·목표 온도, 메모리, 세션 환경 변수, 계획과 검사합. **C-05**: `/var/lib/lomiri-system-compositor/hwc2-device-composition` 있는지, Xwayland 명령줄, 시스템 합성기의 `HWC2 device composition` 로그 줄, `lomiri` 프로세스의 `QSG_*`·`QT_*`·`MIR_*` 변수, `/sys/kernel/debug/dri/0/state` 한 번(셸이 보일 때. 층의 형식과 압축 여부가 거기 보이는지는 기기 확인). **GED 상태**: `/sys/kernel/ged/hal/` 의 `ged_kpi`, `loading_stride_size`, `fallback_interval`, `timer_base_dvfs_margin`, `dvfs_margin_value` | `000-inventory/` | 2분 |
| 가1 | 조용함·온도 문. 시작 온도를 회차 폴더에 적음 | `001-gates/` | 1~3분 |
| 가2 | 조건 A 예열: W1(2240x1400), W2, W3, W4 한 번씩, 버림 | 단계 폴더 | 6분 |
| 가3 | 조건 A, 5바퀴: W1(2240x1400), W2, W3, W4(모든 장면). 사이마다 문 | 항목 × 5 폴더 | 35분 |
| 가4 | 조건 A 한 번: W1 800x600, W3 800x600 | 2 폴더 | 5분 |
| 가5 | 조건 A 화면: W5(3장면 × 20초 × 3), W6(열기·닫기 5번, 허락 시 쓸기), W7. W6 동안 1초마다 `current_freqency`, `gpu_utilization`, `mtk-dvfsrc-devfreq` 의 `cur_freq` 를 같이 적음(GED 가 프레임 시각을 받는지, DRAM 이 어디까지 오르는지의 답) | 항목별 폴더 | 10분 |
| 가6 | 조건 B: 921 MHz 고정 + CPU·DRAM 하한, 되읽기, 예열, 5바퀴 W1(10장면)·W2·W3·W4, 모두 풀고 되읽기 | 항목 × 5 폴더 | 20분 |
| 가7 | (선택) 조건 C: 표 맨 위 고정으로 가6 과 같은 묶음. K 가 못 따라오면 버려짐 | 항목 × 5 폴더 | 가상 연습에서 잼 |
| 가8 | (TL-01 이 이미지에 있을 때) 블롭 잡 기록: 합성기 10초, W1 한 장면, W3 한 장면. 기록기가 앱을 느리게 하므로 측정 반복 밖 | `/home/phablet/kbjm/…` | PARITY 3.1 대로 |
| 가9 | 끝: `opp_logs`, `time_in_state`, 온도, 커널 로그, `du -sh`, `PROGRESS` 에 `done` | `999-end/` | 1분 |

가0~가6, 가9 가 약 80분 [guess: bench]. 그 뒤 `sudo t70pro-gpu-mode panfrost-once`, 소유자가 재시작.

**부팅 B — K** : 같은 명령. 실행기가 모드를 읽고 부팅 A 의 회차에 붙습니다.

| 단계 | 하는 일 | 남는 것 |
|---|---|---|
| 나0 | 가0 과 같은 현황 + `devfreq` 파일들, `devfreq_max_mhz`, panfrost 커널 줄(칩 등급, `frequency hopping is there`), `profiling` 을 1 로. **GL-P1a**: `AFBC_FEATURES`, `TEXTURE_FEATURES_0..3`(TL-02 도구). **C-06**: Mir 의 `Selected rendering driver … for device` 두 줄과 `Enabled linux-dmabuf import support`. `stat -c '%t:%T %n' /dev/dri/*`, `wayland-info`(B1 에 넣음)의 dmabuf 주 장치와 배치 방식 목록. **K-09**: `/proc/interrupts` 의 panfrost 줄, `ps -eLo pid,psr,cls,rtprio,comm` 의 panfrost·`pan_js` 스레드 | `000-inventory/` |
| 나0b | **클록 조절 첫 점검**(실기에서 처음 [doc: DVFS]): `t70-panfrost-dvfs-check.sh -o …`(읽기 20초), 이어서 `--sweep -o …`(921 MHz 까지 모든 점). 안전점이면 여기서 멈추고 기록만 남김: 이 부팅은 판정에 못 씀 | `000b-dvfs/` |
| 나1~나6 | 가1~가6 과 같음(조건 A, 화면, 조건 B). W5 한 번은 `WAYLAND_DEBUG=1` 로 띄워 창 버퍼가 dmabuf 인지와 그 배치 방식을 남김 | 같은 꼴 |
| 나7 | K 만의 켬·끔 비교(판정 밖, 아래 표의 순서가 우선순위). 손잡이는 모두 실행 중에 쓰고 끝에 시작 값으로 되돌림 | 비교마다 폴더 둘 |
| 나8 | 경계 위 점검: `devfreq_max_mhz` 를 962 로 쓰고 `--sweep`, 이어서 9999(표 전체)로 쓰고 `--sweep`. 저장하지 않고 매개변수에 직접 씁니다. 깨끗하면 **조건 C**(가7 과 같은 묶음). 도약이 한 번 실패하면 그 부팅은 끝까지 안전점이라 **맨 뒤**에 둠 | `…-c-…/` |
| 나9 | 끝. `gpu-bench compare` 가 `REPORT.txt` 를 쓰고 `gpu-bench disarm` | `REPORT.txt` |

나7 의 비교(위에서부터, 시간이 되는 데까지)

| # | 손잡이 | 어느 항목으로 | 답하는 것 |
|---|---|---|---|
| 1 | GPU 하한 켬·끔(`min_freq`) | W6 | K-01 이 실제로 빠진 프레임을 줄이는가 |
| 2 | DRAM 최고 켬·끔(`--ddr-top` 과 같은 쓰기) | W2 의 채우기·겹치기, W5 한 장면 | K-03: DRAM 이 한계인가 |
| 3 | tracefs 10초(`irq:irq_handler_entry`, `gpu_scheduler:*`, `sched:sched_wakeup`, `power:cpu_idle`, `drm:drm_vblank_event_delivered`)를 W6 동안. 그 뒤 인터럽트 CPU 와 인터럽트 스레드 `uclamp.min` 을 바꿔 한 번 더. `/sys/kernel/tracing` 이 없으면 "없음"이라고 적고 넘어감 | W6 | K-04·K-09: 잡 넘겨주기에 실제로 얼마가 드는가 |
| 4 | `strace -c -f -p <렌더 스레드>` 10초, `strace -T -e trace=ioctl` 3초 (B1 에 `strace` 넣음) | W6, W1 가벼운 장면 | GL-P5 의 시스템 호출 수, 화면 넘김 호출 안에서 기다린 시간(프레임 16.67 ms 의 나눔) |
| 5 | `PAN_MESA_DEBUG=noafbc` 켬·끔 | W5 한 장면, W7 | GL-P2·GL-P3 |
| 6 | `mesa_glthread=true` 켬·끔 | W1 800x600 | GL-P6 |
| 7 | `vkmark --winsys wayland` 를 `MESA_VK_WSI_DEBUG=buffer` 있이·없이 | 그 자체 | VK-01: 평소에 복사하는 길인가(점수가 같으면 복사 중) |
| 8 | 무거운 창(W1 을 창으로) 하나를 띄운 채 W6 | W6 | C-03·K-06: 클라이언트가 셸을 끌어내리는가 |
| 9 | `autosuspend_delay_ms` 500 | W6 | K-07 |
| 10 | C-01, C-03 스위치를 켜고 세션을 다시 띄워 W5·W6, 그리고 비교 8 을 한 번 더. 세션을 다시 띄우기 전에 소유자에게 알림. 세션이 바뀌므로 비교 가운데 맨 뒤 | W5, W6 | 두 패치의 효과 |

K 가 중간에 멎으면 그 부팅은 끝입니다(다음 부팅은 kbase: `PORT/overlay/system/usr/libexec/t70pro/gpu-mode:36-44`, 다시 읽음 [source]). K 부분은 새 `panfrost-once` 부팅에서 `--resume` 으로 잇고 기록에는 부팅 id 가 둘 남습니다.

선택: 세 번째 부팅(H 다시, 조건 B 의 W1·W2 만, 약 15분 [guess: bench]). 부팅 사이 흔들림을 실제로 재서 아래의 2% 를 잰 값으로 바꿉니다.

### 1.7 판정 규칙

**처리 속도 항목(W1~W4, W7 앞부분)**, 항목 또는 장면 하나, 모드별 5개 값, 클수록 좋음:

- d = 평균(ln K) − 평균(ln H), se = √(분산(ln H)/5 + 분산(ln K)/5), t = Welch 자유도의 한쪽 95% 값(자유도 8 에서 1.86)
- 아래 한계 L = exp(d − t·se), 위 한계 U = exp(d + t·se)
- **통과**: L ≥ 0.98. **탈락**: U < 0.98. 그 사이는 **미정**: 같은 부팅에서 최대 4회 더. 흔들림에 맞춰 0.98 을 넓히지 않습니다.
- 판정 옆에 중앙값 비율과 "앞섬 / 같음 / 뒤짐"(1.00 이 L 과 U 사이면 같음)을 적습니다.
- 묶음(glmark2, vkmark, fbo-bench): 장면들의 기하 평균에 같은 규칙, 그리고 어느 장면도 "탈락이면서 중앙값 비율 0.95 미만"이면 안 됩니다. 장면별 줄은 모두 보고서에 남깁니다.
- 어느 조건이 판정인가: **A**. B 와 C 는 옆에 나란히 적습니다.
- 0.98 과 5회의 근거 [guess: bench]: 고정 클록의 화면 밖 실행이 회마다 1% 흔들린다면 한계의 반폭은 1.86 × √(2 × 0.01² / 5) = 1.2%. 정말 같은 K 는 10번에 9번쯤 통과하고 3% 뒤진 K 는 1000번에 1번도 통과하지 못합니다. 흔들림이 3% 로 재어지면 답은 "미정"이지 "통과"가 아닙니다. 2% 는 부팅 하나씩으로는 볼 수 없는 부팅 사이 차이의 자리입니다.

**빠진 프레임 항목(W5, W6, W7 뒷부분)**: 빠진 프레임 = 프레임 간격이 25 ms(16.67 ms 의 1.5배) 초과. 셋이 모두 맞으면 **통과**:
- (가) K 의 빠진 비율 ≤ H 의 빠진 비율 + 0.5 %p
- (나) K 의 빠진 비율 ≤ 1% (H 가 어떻든. 60 fps 바닥)
- (다) 여유: 같은 장면의 화면 밖 실행(W4)이 조건 A 에서 75 fps 이상(60 의 25% 위) [guess: 소유자는 "여유"의 숫자를 말하지 않았음]
- 함께 적음: 간격의 50·95·99 백분위, 그 단계의 GPU 사용 비율(참고).

**읽는 법 덧붙임**
- H 쪽이 GPU 를 쓰지 않은 항목(W7 이 그럴 수 있음)은 "블롭이 쓰이지 않는 경로"로 표시하고 통과 수에 넣지 않습니다.
- 한쪽에서 아예 못 도는 항목은 비교가 없습니다. K 에서 못 돌면 그 항목은 탈락으로 적고 이유를 붙입니다.
- 열 제한이 걸린 값은 결과가 아닙니다(무효). 각 모드가 85 ℃ 까지 얼마나 버텼는지는 따로 한 줄로 적습니다.

---

## 2. 측정 도구 (회차 전에 만들어 이미지에 넣을 것)

모두 가상 기기(`PORT/tests/qemu-kms.sh`: K 구성의 세션을 QEMU 로 띄움, 다시 읽음) 또는 빌더에서 만들고 시험할 수 있는 크기입니다. 빌더의 긴 빌드 둘이 끝난 뒤에 빌드합니다. 실행 중인 빌드가 읽는 스크립트(`host/build-debs.sh`, `host/build-rootfs.sh`)는 그 빌드가 끝나기 전에 고치지 않습니다.

| id | 부분 | 어디 | 기기 없이 시험 | 품 |
|---|---|---|---|---|
| B1 | 꾸러미: `glmark2-es2-wayland`, 그리고 **`strace`, `wayland-utils`**(다른 보고의 기기 확인이 이 둘을 쓰는데 이미지에 없음) | `PORT/host/build-rootfs.sh:82-91` 의 `extra_packages` | rootfs 다시 만들고 빌더의 Lomiri 가상 기기(`~/vmtest/run2.sh`)에서 `glmark2-es2-wayland --off-screen` 이 창 없이 뜨는지, `-b :duration=5` 가 기본 장면 전체를 도는지 | S |
| B2 | 실행기 `gpu-bench`(`arm`, `run`, `run --resume`, `compare`, `disarm`). 계획은 글자 파일이라 설치 뒤에도 `/userdata` 에서 바꿀 수 있음 | `PORT/overlay/system/usr/libexec/t70pro/gpu-bench` | 가짜 `/sys`·`/proc` 나무와 가짜 프로그램으로 dash 에서 끝까지. 어느 단계에서 죽여도 `--resume` 이 잇는지, 멎는 가짜가 한도에서 잘리는지 | M |
| B3 | 조건: 양쪽 GPU 주파수 읽기·고정, CPU·DRAM 하한, 1초 기록, 조용함·온도 문, 되읽기. K 만의 손잡이(GPU 하한, DRAM 최고, 인터럽트 CPU·`uclamp`, `autosuspend_delay_ms`)와 tracefs 묶음. **풀 때는 0 이 아니라 시작 때 읽은 값으로**(K-01 의 하한을 지우지 않게) | 실행기가 읽는 함수 파일 | 커널 소스의 파일 형식 그대로 만든 가짜 파일로 읽기·고정 시험(표 38점·45점 둘 다). 정상 종료·Ctrl-C·kill 어느 길로 끝나도 풀리는지(클록 조절 점검 스크립트를 시험한 방식 [doc: DVFS 1절 5번]) | M |
| B4 | `fbo-bench`: 창 시스템 없는 EGL(없으면 1x1 pbuffer), 2240x1400 RGBA8 프레임버퍼 객체, 정해진 프레임 순서. 시험: 지우기, 불투명 채우기, 반투명 전체 화면 12겹, 작은 사각형 4000개, 두 번 지나는 흐림, 그리기 호출 2000번, 1024x1024 텍스처 올리기, 작은 되읽기, 4배 MSAA. GLES 2 와 3.0 만 | 포트의 새 꾸러미(`host/build-debs.sh` 가 빌드) | 26.04 arm64 chroot 에서 빌드, llvmpipe 와 panfrost 가짜 커널(drm-shim)에서 모든 시험이 뜨고 JSON 이 다 차는지 | M |
| B5 | `qsg-bench` 와 QML 장면(목록 스크롤, 반투명 겹, 글자 격자, 전체 화면 흐림, 입자, 셸 닮은 장면). 화면 밖 방식과 창 방식. `QSG_INFO` 출력 저장 | 같은 꾸러미 + `/usr/share/gpu-bench/qml` | 이미지의 Qt 5.15 로 chroot 빌드, Lomiri 가상 기기에서 두 방식 실행, 화면 밖 실행이 같은 600장을 두 번 그리는지(몇 장의 해시) | M |
| B6 | 실행 도우미: `uclamp.min` 40%, 벽시계·사용자·시스템 CPU 시간, 스레드가 돈 CPU, 화면 켜 두기 요청을 살아 있는 동안 붙잡음. 초당 기록이 프로세스 상태를 적음 | 같은 꾸러미(또는 `uclampset -m 410` 만으로 최소판) | chroot·가상 기기에서 `/proc/<pid>/sched` 의 값과 JSON | S |
| B7 | vkmark·glmark2 단계 정의와 결과 읽기, 렌더러 검사. **VK-16 의 기기 쪽**: 패널 크기 실행, 화면 실행에 dmabuf 주 장치 기록 | 실행기 계획 + 읽기 스크립트 | 가상 기기에서 받아 둔 glmark2·vkmark 출력으로 읽기 시험. PanVK 줄은 drm-shim 에서 뜨는 데까지 | S |
| B8 | Lomiri 프레임: (가) `arm` 이 `~phablet/.config/environment.d` 에 `QT_LOGGING_RULES=qt.scenegraph.time.renderloop.debug=true` 한 줄(코드 변경 없음), (나) qtmir 에 화면 창별 `frameSwapped` 시각 고리와 요청 시 파일 쓰기, (다) 앱 열기·닫기 5번, 허락 시 `/dev/uinput` 쓸기 | (가)(다) 실행기, (나) qtmir 포크 | Lomiri 가상 기기에서 줄이 나오는지, 파일이 써지는지, 열기·닫기가 셸을 움직이는지 | M |
| B9 | WebGL 페이지, 127.0.0.1 결과 서버(python3 표준 라이브러리), Electron 용 20줄 실행 파일 | `/usr/share/gpu-bench/web` | 맥이나 가상 기기의 Chromium 에서 페이지와 서버 | M |
| B10 | `gpu-bench compare`: 1.7 의 계산, 무효 걸러내기, 조건 A·B·C 를 나란히, 두 부팅에서 달랐던 조건 목록. **크기나 프레임 끝내는 방식이 다르면 비율을 내지 않음. 주파수 상한이 다른 줄에는 표시를 붙임** | python3 표준 라이브러리 | 지어낸 결과 묶음(같음, K 3% 뒤짐, K 5% 앞섬, 시끄러움, 무효, 빠진 장면, 크기 어긋남)으로 판정을 손으로 대조 | S |
| B11 | 연습: (가) 가짜 `/sys` 로 실행기 전체, 단계마다 죽여 보기 (나) 진짜 프로그램들을 Lomiri 가상 기기에서 한 번씩(소프트웨어 렌더링: 뜨고 그리고 결과를 다 쓰는지만) (다) K 가상 기기(`tests/qemu-kms.sh`)에서 부팅 B 의 현황 단계 | 빌더 | 그 자체 | M |
| B12 | K 추세: `gpu-panfrost-test` 에 `glmark2-es2-drm --off-screen -s 2240x1400` 한 줄, 단계마다 클록 상한과 주파수를 `result.txt` 에 | `PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost-test:120-143` | 가짜 프로그램으로 스크립트 실행 | S |
| VK-16 | 가짜 커널(drm-shim) 위의 기록 전용 작은 벤치마크: 그리기 N 번(매번 정점 버퍼와 서술자 묶음을 다시 묶음), `vkCmdDraw*` 와 `vkEndCommandBuffer` 시간, 풀 버퍼 수. VK-02·VK-03·VK-09 의 앞뒤를 잼 | 빌더 `~/src/wt/mesa-feat` 의 시험 도구 | 그 자체(기기 불필요) | S |
| GL-P1a | 레지스터 읽기: `AFBC_FEATURES`, `TEXTURE_FEATURES_0..3`. PARITY 의 TL-02 도구(`DRM_IOCTL_PANFROST_GET_PARAM` 을 번호대로 찍는 프로그램)를 꾸러미에 넣어 나0 와 `gpu-panfrost-test` 가 부름 | 같은 꾸러미 | drm-shim 에서 실행 | S |
| C-05 | H 기준값에 꼭 붙는 기록 셋(가0 에 넣음): 장치 합성 스위치 파일, Xwayland 명령줄, 시스템 합성기 로그 줄 | 실행기 | 가짜 파일 | S |
| C-06 | K 의 로그인 화면이 내는 Mir 안내 줄을 로그로: `kms-greeter` 마지막 줄 `exec "$@"`(다시 읽음)를 표준 출력이 로그로 가게 | `PORT/overlay/system/usr/libexec/t70pro/kms-greeter` | `tests/qemu-kms.sh` 로 띄워 줄이 로그에 보이는지 | S |
| TL-01 | (이미 있는 표) kbase 잡 기록기의 결함을 고쳐 이미지에. 없으면 가8 을 건너뛰고 K-05·K-08·K-06 의 블롭 쪽 질문은 남음 | PARITY TL-01 | PARITY 에 적힌 대로 | 4~8시간 [doc] |
| K-11 | (선택) 주파수 변경 한 번의 길이를 한 회 찍기. 코드가 이미 재고 있음(`PF/panfrost_mt6789.c:400-402`) | 동적 디버그 줄 | 모듈 빌드 | S |

근거 요약
- B1: `strace`, `wayland-info`, `curl` 등이 이미지에 없음 [source: rootfs 목록, 다시 확인]. 보관소에 `strace`(main), `wayland-utils`(universe), `glmark2-es2-wayland`(universe)가 있음 [source: 빌더 `~/.cache/t70pro/debs-chroot/var/lib/apt/lists`, 다시 확인]. 시스템 이미지는 읽기 전용이라 태블릿에서 apt 로 못 넣음(`PORT/host/build-rootfs.sh:26-27`) [source: bench].
- B3: 클록 조절 점검 스크립트 `t70-panfrost-dvfs-check.sh` 는 지금 맥의 스크래치패드에만 있습니다(`…/scratchpad/k-panfrost-dvfs/`) [doc: DVFS 3절]. 나0b 와 나8 이 쓰므로 포트 저장소에 넣어 이미지에 싣습니다(이름에서 장비명은 뺌).
- B2: 같은 방식이 이미 있음(`gpu-panfrost-test` 의 결과 파일과 `sync`, 시간 한도와 커널 줄) [source]. K 에서는 libhybris 의 EGL·Vulkan 파일이 모든 프로세스에 숨겨짐(`PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost-libs:4-8,51-54`) [source: bench].
- B6: `uclampset` 은 이미지의 util-linux 2.41.3 에 있음 [source]. 셸에서 띄운 클라이언트는 `unknown.qtmir` 로 받아들여짐(빌더 `~/src/qtmir/src/modules/QtMir/Application/application_manager.cpp:676-689`) [source: bench, 고정 판 아님].
- B8: 프레임마다 로그 한 줄(초당 120줄)이 작은 코어의 journald 를 지나며 측정을 흔들 수 있습니다(양쪽 같음). (나)가 그것을 피합니다. 첫 회차의 최소는 (가)입니다.
- 이미지를 못 바꾸는 경우의 길: `PORT/tests/gpu-probe/build.sh:37-53` 방식의 묶음을 `/userdata/gpu-bench` 에(몇 MB, 보내기 전에 크기를 말하고 허락) [source: bench].

---

## 3. 기기 없이 지금 할 일

소스만으로 정당한 것(분명한 결함이거나 근거 있는 빠진 기능)만 넣었습니다. 순서는 화면에 미칠 예상 효과가 큰 것부터, 그다음 벤치마크입니다. 효과의 크기는 재지 않았습니다.
작업 트리는 빌더 `~/src/wt/` 아래에 두고, 커밋해서 원격에 올린 뒤 지웁니다.

### 3-A. 첫 회차 이미지에 기본으로 켜서 넣는 것

**K-01 · GPU 클록 하한 = 상한 (화면이 움직이기 시작할 때의 첫 2~4 프레임)** — 품 S
- 결함: 조절기가 32 ms 마다 보고, 부하 30% 를 넘어야 상한으로 가며, GPU 가 50 ms 쉬면 장치와 함께 멈췄다가 깨어난 뒤 한 주기를 다 지나서야 처음 봅니다. 부하 없는 주기는 가장 낮은 점을 고릅니다. 그래서 쉬었다 시작하는 쓸기는 390 MHz 에서 시작해 32~59 ms 뒤에야 상한에 닿습니다 [guess: 아래 상수들에서 계산]. 그동안 921/390 = 2.36배 느립니다.
- 근거 [source]: `PF/panfrost_mt6789.c:787-807`(32 ms, 30, 5, 921 MHz; 다시 읽음), `PF/panfrost_devfreq.c:200-205,346-353,403-423`, `K612/drivers/devfreq/governor_simpleondemand.c:56-82`, `K612/drivers/devfreq/devfreq.c:579-606`(깨어난 뒤 첫 확인은 한 주기 뒤), `:149-159`(하한은 상한에 잘림), `PF/panfrost_drv.c:645-649`(50 ms). 블롭 쪽 GED 는 70% 부하를 목표로 하고 프레임 정보가 없으면 100 ms 마다 최대 3점씩만 올림(`GED/src/ged_dvfs.c:191,369-453,3016-3496`, `GED/src/ged_kpi.c:436-437,1373-1394`).
- 바꿀 것: `PORT/overlay/system/usr/libexec/t70pro/gpu-panfrost` 가 panfrost 를 올린 뒤(조절 상태를 적는 `:149-155`, 다시 읽음) `min_freq` 에 `max_freq` 값을 씁니다. `t70pro-gpu-mode` 에 켜고 끄는 하위 명령 하나, `gpu-max` 가 상한을 바꿀 때 하한도 따라가게. `perf-max` 의 끄기가 `min_freq` 에 0 을 쓰는 곳(`perf-max:99-101`, 다시 읽음)은 하한을 되살리게. 클록 조절 점검 스크립트의 "가만히 있으면 390 MHz" 기대값도 함께 고칩니다. 열 제한과 `gpu-max` 는 여전히 이깁니다(하한이 상한에 잘리므로).
- 덤: 주파수 변경이 화면 켜짐·꺼짐 때 몇 번으로 줄어, 인터럽트를 끈 도약(K-11: `KDM/drivers/clk/mediatek/clk-fhctl-mcupm.c:21,127-162`)과 안전점에 빠질 기회가 같이 줄어듭니다.
- 기기 없이 확인: 호스트 모형(`…/scratchpad/k-panfrost-dvfs/simtest`)에 "상한보다 높은 하한은 잘림", "안전점에서도 가장 낮은 점으로 보고" 추가. 포트 스크립트는 가짜 루트 시험(`scripttest/port.sh` 방식). `tests/qemu-kms.sh check`(조절 장치가 없는 가상 기기에서 조용히 넘어가는지).
- 기기에서 확인: 10초 쓸기 동안 `trans_stat`·`cur_freq` 를 하한 있이·없이(비교 1), 프레임 간격, `gpu2` 85 ℃ 에서 냉각 단계가 실제로 상한을 내리는지.
- 위험: 화면이 켜진 동안 전압이 높게 유지됩니다(GPU 는 쉴 때 여전히 전원이 내려감). 전력보다 성능이라는 소유자 기준에 맞습니다.

### 3-B. 첫 회차 이미지에 넣되 스위치 뒤(기본 끔), 회차에서 켬·끔 비교

**C-01 · K 의 60 → 30 fps 낭떠러지: 화면 넘김 기다림을 늦은 프레임에서만 미루기** — 품 M
- 결함: `DisplaySink::post()` 가 출력이 하나면 넘김을 예약하고 곧바로 그 넘김을 기다립니다. Qt 의 다음 프레임은 그 뒤에야 시작합니다. mediatek 의 넘김 호출은 호출 안에서 GPU 를 기다립니다. 그래서 Qt 의 CPU 일 + GPU + 커널 커밋이 한 주사(16.67 ms) 안에 줄지어 들어가야 하고, 18 ms 짜리 프레임이 이어지면 55 가 아니라 30 fps 가 됩니다. H 는 한 프레임을 되풀이하고 넘어갑니다.
- 근거 [source]: `MIR2/src/platforms/gbm-kms/server/kms/display_buffer.cpp:186,204,250-251`(다시 읽음: "making us double-buffered"), `display_sink.h:89`(다른 갈래를 켜는 값은 어디서도 안 정해짐), `kms_page_flipper.cpp:79-81,129,175-186`, `QTMIR/…/platformscreen.cpp:597-622`, `V1/mtk_drm_drv.c:2439-2446`(호출 안에서 GPU 펜스를 기다림), `:2520,2568`. H 쪽: `MIR2/…/displayclient.cpp:326-388`, `MA2/…/real_hwc2_wrapper.cpp:414-421`. [doc] 같은 고리를 도는 kmscube 가 390 MHz 에서 37 fps = 프레임당 1.63 주사(`…/scratchpad/kms-flip.md`).
- 바꿀 것: mir2-packaging 의 새 패치. `post()` 에서 넘김이 제때 예약됐으면 지금처럼 바로 기다리고, 다가오는 화면 완료에 맞추기엔 늦게 예약됐으면(마지막 넘김 시각에서 주사 주기 − 여유보다 더 지남) 기다림을 건너뜁니다. 기다림은 다음 `post()` 첫머리(`:186`)에서 이미 일어납니다. 넘김 시각은 `KMSPageFlipper::wait_for_flip` 이 이미 돌려줍니다. 환경 변수 스위치 하나로 끄고 켤 수 있게.
- 필요한 버퍼 3장은 있음: Mesa 의 GBM 표면은 4장(`MESA/src/egl/drivers/dri2/egl_dri2.h:355`, `platform_drm.c:88-100`) [source].
- 예상 효과: 프레임 사슬이 16.7~33.3 ms 일 때 30 fps → 약 1000/T fps. 한 주사 안에 들면 변화 없음. 그런 프레임이 실제로 얼마나 되는지는 모릅니다.
- 기기 없이 확인: Mir 의 KMS 가짜 장치 단위 시험, `tests/qemu-kms.sh` 로 Lomiri 를 띄워 `check`. 속도는 기기에서만.
- 기기에서 확인: 비교 10. 프레임 시간이 17~25 ms 인 장면에서 초당 넘김 수 앞뒤, 가벼운 장면에서 지연이 그대로인지.
- 위험: 늦는 동안만 지연이 한 주사 늘어남. 두 번째 넘김이 걸려 있으면 이 커널은 `-EBUSY`(`V1/mtk_drm_drv.c:2342-2356`)인데 `:186` 의 기다림이 막습니다.

**C-03 · K 만: 클라이언트의 덜 끝난 GPU 일이 셸 전체를 세움 — 다 그릴 때까지 버퍼를 붙잡기** — 품 M
- 결함: panfrost 는 잡이 만지는 모든 버퍼의 모든 펜스를 기다리고, 읽기만 한 텍스처에도 자기 펜스를 쓰기로 답니다. Mesa 의 Wayland 클라이언트는 이번 프레임의 GPU 일을 기다리지 않고 커밋합니다. 그래서 셸의 잡이 클라이언트 잡 뒤에 서고, 넘김 호출이 그 잡을 기다립니다. Mir 는 명시 동기일 때만 붙잡는데 이 드라이버들에서는 그 규약을 못 냅니다. H 에서는 클라이언트가 커밋 전에 자기 펜스를 기다립니다.
- 근거 [source]: `PF/panfrost_job.c:273,289`, `MESA/src/egl/drivers/dri2/platform_wayland.c:1847,1884-1887,1967`, `MIR2/src/server/frontend_wayland/wl_surface.cpp:654-740`(다시 읽음: 명시 동기점만), `MIR2/…/gbm-kms/server/kms/platform.cpp:448-463`, `wayland_connector.cpp:395-396`, `PF/panfrost_drv.c:589`(타임라인 없는 `DRIVER_SYNCOBJ`), `V1/mtk_drm_drv.c:11294-11295`, `HYB/…/wayland_window.cpp:262-267`.
- 바꿀 것: mir2-packaging 패치. `WlSurface::commit()` 에서 명시 동기점 없이 dmabuf 가 붙으면 그 dmabuf 를 읽기 가능해질 때까지 poll 하고, 신호가 오면 커밋을 적용합니다(명시 동기용으로 이미 있는 "대기 중 버퍼" 틀을 씀). 그동안 앞 버퍼가 화면에 남습니다. 시간 한도 필수. 스위치 뒤.
- 예상 효과: GPU 를 많이 쓰는 클라이언트(게임, Waydroid, 브라우저 캔버스)가 있을 때 셸이 자기 속도를 지킴. 셸 혼자일 때는 없음. 크기 모름.
- 기기 없이 확인: Mir 단위 시험. 가상 기기(virtio-gpu)는 규약 쪽만 보여 줌.
- 기기에서 확인: 비교 8 과 비교 10. 무거운 창이 있을 때와 없을 때 셸의 초당 넘김 수, 패치 앞뒤.
- 위험: 끝나지 않는 클라이언트는 옛 그림에 머무름. panfrost 가 읽는 쪽도 쓰기로 표시해서, 다시 쓰는 버퍼는 셸 자신의 앞선 잡도 기다립니다(짧음).

**K-03(가) · K 에서 DRAM 하한 스위치** — 품 S
- 빠진 기능: 블롭 쪽은 `mtk_gpu_qos` 가 GPU 가 하는 일을 SSPM 펌웨어에 알려 DRAM 단계를 올립니다. K 에서는 그 모듈을 빼고 panfrost 노드에는 대역 요청이 없습니다.
- 근거 [source]: `KDM/drivers/gpu/mediatek/gpu_bm/gpu_bm.c:178-219,249-283,576-593`, `gpu_bm.h:31-37`, `KB/backend/gpu/mali_kbase_jm_rb.c:1388-1403`, `PORT/modules/panfrost.vendor_dlkm.exclude`, `perf-max:81-89`. [doc] DVFS 6절.
- 바꿀 것: K 시작 스크립트에 "화면이 켜진 동안 DRAM 최고 단계" 스위치(기본 끔). `perf-max` 가 쓰는 같은 파일(`/sys/class/devfreq/mtk-dvfsrc-devfreq/userspace/set_freq`). 이미지에 넣어 두면 첫 숫자 뒤 새 이미지 없이 켤 수 있습니다. 장치 나무 쪽(`interconnects` + 점마다 `opp-peak-kBps`)은 초안만.
- 예상 효과: 모름. 없을 수도, 2240x1400 전체 화면 채우기의 가장 큰 한계일 수도 있습니다. 전체 화면 한 번이 12.5 MB(2240 × 1400 × 4), 60 fps 면 753 MB/s 이고 표시 쪽이 같은 양을 다시 읽습니다 [계산].
- 기기 없이 확인: 가짜 sysfs 로 스크립트. 기기에서: 비교 2, 그리고 조건 A 와 B 의 K 차이(조건 B 가 DRAM 최고를 포함).
- 위험: DRAM 최고 단계의 대기 전력과 열.

**K-09 · K 에서 GPU 를 돕는 스레드의 CPU 자리 스위치** — 품 S
- 근거 [source]: 포트가 `sched_util_clamp_min_rt_default` 를 0 으로 둠(`PORT/overlay/system/usr/libexec/t70pro/cpu-tune:7-9,83`)이라 실시간인 panfrost 잡 인터럽트 스레드가 자기 묶음의 주파수를 올리지 않습니다. 인터럽트 자리 지정은 포트 어디에도 없습니다(`overlay/`, `host/` 에 `smp_affinity` 없음). 블롭은 하드 인터럽트 안에서 처리하므로 해당 없음(`KB/backend/gpu/mali_kbase_irq_linux.c:60-102,240`). 인터럽트가 CPU0(작은 코어)에 떨어진다는 것은 [guess].
- 바꿀 것: `gpu-panfrost` 에 스위치(기본 끔): panfrost 잡 인터럽트를 큰 코어 둘(또는 Lomiri 가 도는 코어)로, `irq/*-panfrost-job`·`-mmu` 스레드에 `uclamp.min`. K 의 로그인 화면도 repowerd 의 올림을 받는지 확인.
- 기기 없이 확인: 가짜 `/proc`·sysfs. 기기에서: 비교 3.
- 위험: 큰 코어 둘을 렌더 스레드와 다툼. 두 자리를 다 재 봅니다.

### 3-C. 지금 써 두고 가상·가짜 커널 확인까지. 싣는 것은 4절에서 정함

화면 쪽

**KP-01 묶음 · panfrost 커널 접점(uAPI) 1.6 을 K 이미지에 + 셸의 GPU 우선순위 (K-06 = GL-P9 = C-04, VK-05, K-10 일부, GL-P4 의 전제)**
- 빠진 기능 [source]: 커널이 1.2(`PF/panfrost_drv.c:599-600`, 다시 읽음). 그래서 우선순위는 보통 하나뿐(`PF/panfrost_job.c:912-928`, `T/src/panfrost/lib/kmod/panfrost_kmod.c:304-320`), 캐시되는 CPU 매핑이 없음(`panfrost_kmod.c:325-333`, `PF/panfrost_gem.c:262`), Mir 는 우선순위를 요청하지 않음(`MIR2/…/gbm-kms/server/buffer_allocator.cpp:452-457`). kbase 에는 우선순위 넷과 부드러운 멈춤이 있음(`KB/mali_kbase_config_defaults.h:122-165,381`, `KB/backend/gpu/mali_kbase_jm_rb.c:1414-1423`). [doc] 1.3~1.6 가지는 있고 모듈로만 빌드해 봄(PARITY KP-01, KP-02).
- 할 일: 클록 조절 커밋 위에 그 가지를 합쳐 전체 Kleaf 빌드(빌더가 빌 때), `tests/qemu-kms.sh` 로 부팅. qtmir/Mir 의 출력 맥락에 `EGL_IMG_context_priority` HIGH 요청(거절되면 그대로 진행). 커널 쪽 작은 규칙: 더 높은 우선순위에 대기 잡이 있으면 자리의 둘째 칸에 낮은 우선순위 잡을 넣지 않기. PanVK 쪽: FAU 덩어리를 지역 배열에 만들어 한 번에 복사(`T/src/panfrost/vulkan/panvk_vX_cmd_push_constant.c:71-73` 의 읽고-고쳐-쓰기 없애기).
- 주의 둘 [source]: (1) 1.4 부터 버퍼 이름표가 호출 하나씩이라 Mesa 의 버퍼 캐시 왕복마다 호출 둘이 늡니다(`T/…/panfrost_kmod.c:763-788`, GL-P5). 이미지의 GL 인 Mesa 26.0.8 도 그런지는 확인 필요. (2) 1.6 이면 PanVK 가 `vkEndCommandBuffer` 마다 풀 버퍼를 통째로 비웁니다(`T/src/panfrost/vulkan/jm/panvk_vX_cmd_buffer.c:459`, `panvk_mempool.c:265-277`).
- 기기에서 확인: `vulkaninfo` 에 `HOST_CACHED` 종류와 드라이버 판 1.6, 16 MiB 되읽기 시간, 비교 8 을 우선순위 있이·없이.
- 화면 효과: 셸 혼자일 때는 없음. 클라이언트가 GPU 를 채울 때 셸이 기다리는 양이 "클라이언트 잡 둘까지"에서 "돌고 있는 하나"로. 블롭과의 동등에는 지금 아마 영향 없음 [guess: H 에서 Mir 가 블롭에 우선순위를 요청한다는 흔적도 없음].

**GL-P2 · v9 에서 렌더 대상의 버퍼 배치 방식 고르는 순서** — 품 S
- 결함 [source]: 합성기가 배치 방식 목록을 주면 panfrost 는 자기 선호 목록에서 그 안에 있는 첫 항목을 고르는데, 선호 목록이 32x8 큰 블록 방식으로 시작합니다(`MESA/src/gallium/drivers/panfrost/pan_resource.c:1173-1197`, `MESA/src/panfrost/lib/pan_format.h:26-55`, 둘 다 다시 읽음). v9 의 타일은 16x16 이라 32 폭 블록은 타일을 넘습니다. 그러면 바뀌지 않은 타일 건너뛰기(CRC)가 거절되고, 깨끗한 타일도 늘 쓰고, 부분 다시 읽기가 전체가 됩니다(`T/src/panfrost/lib/pan_desc.c:51-65,101-126,1347-1361,1378-1401`, `pan_desc.h:404-412`). Mesa 의 Wayland EGL 은 합성기의 목록을 그대로 드라이버에 넘기고(`platform_wayland.c:1180-1225`), Mir 는 EGL 이 알려 주는 배치 방식을 모두 광고합니다(`MIR2/src/platform/graphics/linux_dmabuf.cpp:112-170`, 다시 읽음).
- 조건(기기 확인): AFBC 가 켜져 있을 것(GL-P1a 의 레지스터). 셸 자신의 출력은 선형이라 해당 없고 Qt·GTK·Chromium **클라이언트 창**이 해당됩니다: 프레임마다 12 320 타일(140 × 88) 전부를 씀.
- 할 일: 아키텍처 10 미만에서는 소비자가 32x8 만 받는 경우가 아니면 16x16 을 먼저 고르게(`panfrost_resource_create_with_modifiers` 의 순서, 또는 PanVK 만 쓰는 적합성 검사 `T/src/panfrost/lib/pan_mod.c:246-249` 를 부름). 가짜 커널에서 "Wayland 식 목록을 주면 어느 방식이 뽑히는지" 단위 시험.
- 실을 길: 이미지의 GL 은 배포판 Mesa 26.0.8 이고 우리 트리의 것은 PanVK 뿐입니다 [source: rootfs 목록, 다시 확인; `PORT/host/build-debs.sh:29-35,253-254`]. 그래서 이 패치는 GL-P8 의 결정(4절) 뒤에야 태블릿에 갑니다. 패치 없이 기기에서 먼저 볼 수 있는 것: 비교 5(`PAN_MESA_DEBUG=noafbc`).

**K-04(1)(2) · 잡 넘겨주기: 스케줄러 작업 큐를 높은 우선순위로, 잡이 도는 동안 CPU 잠 깊이 제한** — 품 각 몇 줄
- 구조 차이 [source]: kbase 는 잡 완료를 하드 인터럽트에서 처리하고 기다리던 잡을 그 자리에서 하드웨어에 씁니다(`KB/backend/gpu/mali_kbase_irq_linux.c:60-102,240`, `KB/mali_kbase_js.c:1403-1410,2887-2941`, `KB/backend/gpu/mali_kbase_jm_rb.c:1409-1432`). panfrost 는 하드 인터럽트 → 인터럽트 스레드 깨움 → 펜스 신호 → 보통 우선순위 작업 큐의 일꾼 깨움 → 레지스터(`PF/panfrost_job.c:480-492,595-607,800-829,872-878`, `SCHED/sched_main.c:372-375,1176-1227`, `SCHED/sched_entity.c:417-460`). 프레임당 넘겨주기가 적어도 둘.
- 할 일: `drm_sched_init()` 에 `WQ_HIGHPRI` 순서 작업 큐를 따로 넘김(`PF/panfrost_job.c:872-878`), 잡이 걸려 있는 동안 `cpu_latency_qos` 요청. 모듈 빌드, QEMU 에서 잠금 검사.
- 효과 크기는 [guess](넘겨주기 하나에 0.1~0.3 ms). 비교 3 의 추적이 실제 값을 줍니다. 싣는 것은 그 뒤.

벤치마크·앱 쪽 (PanVK 는 우리 트리라 바로 실을 수 있고, 후보 빌드를 기기 묶음의 `drivers/` 아래 나란히 두면 같은 부팅에서 견줄 수 있음 [doc: PARITY 3.2]. 묶음을 보낼 때는 크기를 말하고 허락)

**VK-02 · v9 그리기 경로: 섞기·깊이/스텐실·DCD 서술자를 바뀔 때만 다시 만들기** — 품 S
- 결함 [source]: `T/src/panfrost/vulkan/jm/panvk_vX_cmd_draw_valhall.c:763-794`(섞기), `796-856`(깊이/스텐실), `860-988`(DCD)이 `1549-1569` 에서 조건 없이 매 그리기마다 불립니다. `panvk_vX_blend.c:269-450` 의 `blend_emit_descs()` 는 끝에서 `FS_PUSH_UNIFORMS` 를 무조건 바뀜으로 표시(`:447`)해서 조각 셰이더 FAU 덩어리도 매 그리기마다 다시 올라갑니다. CSF 경로는 같은 셋을 바뀜 목록으로 막습니다(`csf/panvk_vX_cmd_draw.c:1122-1137,2618-2637,2940-`).
- 할 일: 마지막 섞기·깊이/스텐실 주소와 싸 둔 DCD 를 명령 버퍼 상태에 두고 CSF 가 쓰는 바뀜 목록에서만 다시 만듦.
- 효과: 그리기가 많은 부하(Zink, DXVK 식, 게임 엔진). vkmark 는 없음(그리기가 적음). 크기는 [guess].
- 기기 없이: 가짜 커널에서 pandecode 출력이 앞뒤 같은지, VK-16 의 작은 벤치마크. 기기에서: dEQP-VK 의 `dynamic_state`, 섞기·깊이·스텐실, `extended_dynamic_state` 묶음이 앞뒤 같은지.
- 위험: 바뀜 목록에서 빠진 상태 하나 = 낡은 서술자 = 틀린 그림.

**VK-09 · 서술자 풀: 큰 조각, 배치가 만진 버퍼만 목록에** — 품 S
- 결함 [source]: 조각이 64 KiB 에 버퍼 하나씩(`jm/panvk_vX_cmd_buffer.c:567-577`, `panvk_mempool.c:37-121`), 배치마다 명령 버퍼의 세 풀 버퍼 전부를 목록에 넣고("FIXME: should be done at the batch level") O(n²) 로 겹침을 뺍니다(`jm/panvk_vX_gpu_queue.c:258-300`). 커널은 목록의 버퍼마다 잠그고 의존과 펜스를 답니다(`PF/panfrost_job.c:261-300`).
- 효과: 그리기가 많은 프레임. vkmark 없음.

**VK-08 · 제출마다의 시스템 호출 줄이기** — 품 S
- [source]: 배치마다 제출 호출 둘(`jm/panvk_vX_gpu_queue.c:71-84,110-128`), 신호할 객체마다 내보내기·들이기·닫기 셋(`:158-179,319-325`), MSAA 가 없어도 표본 위치 버퍼를 늘 목록에(`:289`).
- 효과: 프레임 수가 높은 vkmark 에서 조금 [guess], 60 fps 에서는 안 보임.

**VK-03 · 서술자·정점 버퍼 묶기의 바뀜 표시를 잘게** — 품 M
- [source]: 묶을 때마다 비교 없이 `DESC_STATE`(`panvk_vX_cmd_desc_state.c:365-386`, `:372` 의 TODO), 그 표시나 정점 버퍼 바뀜이 정점 쪽 묶음(속성 16칸 전부)과 조각 쪽 묶음을 다 다시 쌉니다(`valhall.c:437-511,558-572,700-721`). Zink 는 PanVK v9 에서 서술자 버퍼 방식을 고르므로(`T/src/gallium/drivers/zink/zink_screen.c:4168-4178`) 서술자가 바뀔 때마다 이 길을 탑니다.
- 위험: 중간. 모든 Valhall GPU 의 모든 그리기가 지나는 길.

**GL-P5 · GL 배치마다의 고정 비용(풀기·다시 매핑, madvise, 기다림, 이름표, 제출 둘)** — 품 S~M, 계수 먼저
- [source]: 캐시로 돌아가는 버퍼를 매핑 해제(`T/src/gallium/drivers/panfrost/pan_bo.c:446-448`), madvise(`:262`), 이름표(`:278,409`); 꺼낼 때 기다림·madvise(`:200,207`), mmap(`:391-396`); 배치마다 64 KiB 풀을 받고 돌려줌(`pan_job.c:68-77,137`), 제출 호출 둘(`pan_jm.c:181-227`).
- 지금 할 일: 가짜 커널에서 `PAN_MESA_DEBUG=perf` 로 셸의 QML, Qt 클라이언트, glmark2 장면, Chromium 내용 셸의 **프레임당** 배치 수·임시 버퍼 복사(GL-P3)·그림자 복사(GL-P4)·버퍼 캐시 왕복을 셉니다. 그 수가 GL-P3·P4·P5 패치의 순서를 정합니다. 패치(캐시된 버퍼를 매핑된 채 두기, 맥락마다 풀 버퍼 유지, 캐시 넣고 뺄 때 이름표 호출 생략)는 써 둡니다.
- 실을 길: GL-P2 와 같음(GL-P8).

**GL-P7 · 셰이더 컴파일러 셋의 비교(재기만)** — 품 M
- [source]: 이미지의 26.0.8 은 옛 C 뒷단만, 트리의 C 뒷단은 최적화가 더 있고, 트리는 v9 에서 Rust 컴파일러 Kraid 가 기본(`T/src/panfrost/compiler/pan_compiler.c:55-80`, `meson.options:934-938`; v9 지원은 2026-09 부터).
- 할 일: 가짜 커널에서 같은 셰이더 묶음(Qt Quick, glmark2, Skia)을 세 컴파일러로 돌려 명령 수·주기 어림을 비교(`BIFROST_MESA_DEBUG=shaderdb`). GL-P8 결정의 재료입니다.

**GL-P6 · glthread 를 프로그램별로 켜는 drirc 항목 준비** — 품 S
- [source]: panfrost 는 스레드 맥락을 안 쓰고 glthread 는 기본 꺼짐, 큰 코어 5개 미만이면 Mesa 규칙이 끔(`T/src/gallium/auxiliary/pipe-loader/driinfo_gallium.h:3`, `util/u_driconf.c:100-121`). 효과는 [guess]. 비교 6 이 잰 뒤에 켭니다. 전체로 켜지 않습니다.

**VK-10 · v9 에서 CRC(PARITY MV-09)** — 품 M
- [source] `T/src/panfrost/vulkan/panvk_image.c:472-474`(아키텍처 10 이상만), [doc] 블롭은 씀. 부분만 다시 그리는 Vulkan 클라이언트에만 효과. vkmark 는 거의 없음. 세 부하 가운데 급하지 않습니다.

---

## 4. 첫 숫자 뒤에 할 일 (재야 고를 수 있는 것)

| id | 무엇 | 어느 숫자가 정하나 | 품 |
|---|---|---|---|
| K-02 | K 의 기본 상한을 표 전체로(1003 MHz, MT6789T 면 1100 MHz). 코드는 있고 호스트 모형을 통과했으나 실기에서 돈 적 없음(`PF/panfrost_mt6789.c:388-411,298-324,413-422`) | 나8 의 경계 위 훑기가 깨끗한지, 충전 중 1003 MHz·856 mV 에서 `gpu2` 온도, 조건 C 의 판정. 조건 A 가 클록 때문에 탈락이면 이것이 첫 일 | S |
| K-03 | DRAM: 스위치를 기본 켬으로 할지, 장치 나무의 `interconnects` + `opp-peak-kBps` 로 갈지, 어느 단계가 필요한지 | 비교 2, K 의 조건 A 와 B 차이, 같은 부하에서 H 와 K 의 `mtk-dvfsrc-devfreq` `cur_freq`·`trans_stat` | S |
| K-09 | 인터럽트 자리·`uclamp` 를 기본으로 할지 | 비교 3 | S |
| K-04(1)(2)(3)(4) | (1)(2) 를 실을지. (3) 완료 처리를 하드 인터럽트로(잠금이 전부 irqsave 로 바뀜), (4) 기다리던 잡을 완료 경로에서 바로 시작 | 비교 3 의 "인터럽트 → `drm_run_job`" 간격 | M |
| C-02 | 넘김을 도우미 스레드에서(Qt 의 CPU 일이 앞 프레임의 GPU 일과 겹치게). C-01 뒤에 | 프레임 16.67 ms 가 Qt CPU / GPU / 커밋으로 어떻게 나뉘는지(비교 4, Qt 프레임 줄) | M |
| GL-P8 | GL 을 어느 Mesa 로 낼지: 배포판 26.0.8 그대로 / 26.0.8 에 패치 / 트리(27.0-devel, Kraid 포함). GL-P2·P3·P4·P5 가 여기에 달림 | 조건 B 에서 GLES 항목(W1, W2, W4)이 뒤지는지, GL-P7 의 비교, 비교 5 | L |
| GL-P3 | AFBC 텍스처에 CPU 로 올릴 때마다 임시 복사 + GPU 복사 + 제출(`T/…/pan_resource.c:1579-1617,2364-2370`; 전체 덮어쓰기 8번 뒤에야 선형 `:1954-1989`) | 3-C 의 프레임당 계수, 비교 5 의 W7 | M |
| GL-P4 | 쓰기 결합 매핑에서의 CPU 읽기, 쓰는 중인 자원의 부분 갱신이 버퍼 전체를 복사(`:1643-1661,1697-1700`). 1.6 필요 | 계수("Shadow resource creation"), KP-01 이 들어간 뒤 | M |
| GL-P1b = C-10 | K 의 화면 출력 버퍼가 선형(벤더 평면이 배치 방식 목록을 안 냄 `V1/mtk_drm_plane.c:844-847`; Mir 가 배치 방식 없이 `drmModeAddFB2` `MIR2/…/gbm_display_allocator.cpp:81-82`). OVL 은 32x8 AFBC 를 읽을 수 있음(`KDM/…/platform/mtk_drm_6789.c:32-45`). 다만 v9 에서 32x8 은 GL-P2 의 값을 치름 | GL-P1a 의 레지스터, H 가 클라이언트 대상에 압축을 쓰는지(평면 상태), K 에서 DRAM 최고일 때와 아닐 때 프레임 시간(비교 2) | L |
| K-05 = VK-07 | 한 프로세스의 잡이 줄지어서만 돎(커널이 모든 버퍼를 쓰기로 봄 `PF/panfrost_job.c:261-290`; Mesa 는 장치에 타일러 힙 하나 `T/…/pan_jm.c:109-146,416-419`, PanVK 는 큐 동기 객체 하나 `jm/panvk_vX_gpu_queue.c:244,306`). 정점/타일러 일이 앞 프레임의 조각 일과 못 겹침 | 가8 의 블롭 잡 기록에서 두 자리가 실제로 겹치는지. 겹치지 않으면 하지 않음 | L~XL |
| K-08 | 잡 시작·끝의 캐시 비우기 방식(panfrost 는 늘 비우고 무효화 `PF/panfrost_job.c:222-238`; kbase 는 이 GPU 에서 끝에 비우기만 `KB/backend/gpu/mali_kbase_jm_hw.c:119-238`) | 가8 의 `core_req` 표시. 낡은 캐시 = 깨진 그림이라 dEQP 와 그림 비교 없이는 안 함 | M |
| K-10 | 2 MiB 쪽, 힙 늘리기, 줄이개 잠금 | kbase 의 큰 쪽 지원이 켜져 있는지(`KB/Kconfig:183-195` 는 기본 y, 이 빌드는 미확인), 큰 대상에서 조건 B 의 차이 | L |
| K-07 | 자동 멈춤 지연을 500~1000 ms 로. 블롭보다 뒤진 것은 아님(50 ms 대 10 ms) | 비교 9 | S |
| VK-01 | Wayland 화면 실행에서 present 마다 전체 복사가 일어나는지. **소스로는 일어나지 않을 것으로 봄**(5.3 참고) | 나0 의 dmabuf 주 장치와 `/dev/dri` 번호, 비교 7 | S |
| VK-06 | dispatch·계산 복사마다 배치 하나(`jm/panvk_vX_cmd_dispatch.c:124-125,296`) → 한 사슬로 | 같은 사슬의 뒤 잡이 앞 계산 잡의 쓰기를 캐시 비우기 없이 보는지(기기에서만) | M |
| VK-04 | `firstInstance` 를 잡의 인스턴스 오프셋 칸에(블롭 방식 [doc]) | 그 칸이 나눗수·`gl_InstanceIndex` 와 어떻게 도는지(기기에서만) | M |
| VK-12 | 프리미티브 돌리기 허용(`valhall.c:1103-1105` 는 늘 끔, GL 쪽은 켬). 효과는 0 일 수도 | vkmark 정점 장면 앞뒤, dEQP 의 평면 음영·대표 정점 묶음 | S |
| VK-13 | v9 에서 여러 간접 그리기 내놓기. 블롭에도 없는 기능이라 동등 이상의 조건은 아님 | 도우미 잡의 첫 실기 결과 | M |
| VK-11 = GL-P7 의 뒷부분 | 유니폼 값을 FAU 로(블롭의 파일럿 셰이더, PARITY MV-14) | 먼저 대상 장면의 셰이더에서 UBO 읽기 수를 세어 위 한계를 봄. 조건 B 에서 셰이더에 묶인 장면이 뒤질 때만 | XL |
| GL-P10 | v9 의 GL 간접 그리기가 CPU 흉내(`T/…/pan_cmdstream.h:26`, `pan_cmdstream.c:3580-3584`). 세 부하는 안 씀 [guess] | PARITY GL-01 의 차례 | M |
| GL-P11 | 작은 것들: 깊이/스텐실 다시 읽기가 모든 타일(`pan_fb_preload.c:1210-1229`), 제출마다 손상 영역 초기화(`pan_job.c:762-777`), `panfrost_overdraw_alpha` 조건이 주석과 반대(`pan_cmdstream.h:117-133`), 계층 마스크·힙 꼭대기, 첫 그리기 때 컴파일, 그리기마다 서술자 전체 다시 만들기 | 블롭 잡 기록과 한 줄짜리 실험 | S |
| VK-14, VK-15 | 저장하는 MSAA 의 별도 해소 패스, 두 번 기록되는 보조 명령 버퍼 | 세 부하 밖. 그런 앱이 나올 때 | M, L |
| C-08, C-09 | 포인터를 하드웨어 층에, 전체 화면 영상의 직접 출력 | H 에도 없는 것이라 동등 이상의 조건이 아님. 나중 | L, XL |

C-07 은 할 일이 없습니다(렌더 고리, 손상 영역, 포인터 그리기는 두 모드가 같음: `QTMIR/…/qpa/mirserverintegration.cpp:93-104`, `LOMIRI/src/main.cpp:40-44`, `MIR2/…/buffer_allocator.cpp:291-298` [source]).

---

## 5. 가정과 모르는 것

### 5.1 가정 (틀리면 계획이 바뀜)

1. 0.98(2% 허용), 모드별 5회, 빠진 프레임 25 ms, +0.5 %p, 1%, 여유 75 fps 는 bench 보고의 제안입니다. 소유자가 "동등 이상"을 허용 없이(L ≥ 1.00) 원하면 규칙은 그대로 두고 숫자만 바꿉니다. 그 경우 정말 같은 K 가 통과할 확률이 크게 떨어집니다.
2. 판정은 조건 A(이미지 기본)입니다. 첫 회차의 K 기본 = 상한 921 MHz + K-01 하한. 상한을 푼 결과는 조건 C 로 따로 봅니다.
3. 첫 회차의 K 커널은 접점 1.2 그대로이고, KP-01 묶음은 전체 빌드와 가상 부팅을 통과한 뒤 다음 회차에 싣습니다(한 번에 바뀌는 것을 줄이고, PanVK·GL 의 동작이 같이 바뀌기 때문). 소유자가 한 회차에 다 싣기를 원하면 넣되 현황 기록에 판을 남깁니다.
4. C-01·C-03·K-03·K-09 는 기본 끔으로 싣고 나7 에서 켜 봅니다. 실기에서 한 번도 돌지 않은 Mir 패치를 한 번뿐인 K 부팅의 기본으로 두지 않기 위해서입니다.
5. 모든 벤치마크에 `uclamp.min` 40% 를 주는 것이 "앞에 있는 앱"과 같은 조건이라고 봅니다 [source 의 repowerd 설정에서].
6. 이미지의 GL 은 Mesa 26.0.8 이고, 트리(27.0-devel)에서 읽은 Wayland 교환 경로·kmsro 장치 처리·버퍼 캐시가 26.0.8 에서도 같다고 봅니다. gl 보고는 CRC 판정과 선호 목록의 차이만 26.0.8 에서 직접 확인했습니다.
7. 부팅 하나씩으로는 부팅 사이 흔들림을 못 봅니다. 2% 가 그 자리를 대신합니다(세 번째 부팅을 허락하면 잰 값으로 바꿈).
8. 시간 어림(부팅당 약 80분 등)은 bench 보고의 [guess] 이고 나7·나8·조건 C 의 시간은 없습니다. 가상 연습(B11)에서 잰 값으로 채웁니다.
9. bench·kernel 보고가 읽은 빌더의 `~/src/mir`, `~/src/qtmir` 는 포트가 고정한 판이 아닙니다. 거기서 온 두 주장(qtmir 가 합성기 보고를 안 부름, 셸에서 띄운 클라이언트가 받아들여짐)은 B8·B6 을 만들 때 고정 판에서 다시 봅니다.

### 5.2 모르는 것 (어디서 답이 나오나)

| 질문 | 답이 나오는 곳 |
|---|---|
| 칩 등급: MT6789(블롭 최고 1003 MHz)인가 MT6789T(1100 MHz)인가 | 가0 `SegmentID`, 나0 panfrost 커널 줄 |
| GED 가 우분투 터치의 H 에서 프레임 시각을 받는가(안 받으면 100 ms 마다 3점씩만 올라, 블롭 기준 자체가 시작 구간에서 느림) | 가0 의 GED 값, 가5 의 초당 주파수 |
| glmark2 가 libhybris 의 EGL 에서 뜨는가. 안 뜨면 GLES 비교는 W2·W4 만 | 가2 |
| vkmark 가 감싸개 ICD 로 도는가, 그 그림 버퍼가 GPU 것인가. 블롭 Vulkan 을 감싸개 없이 부를 수 있는가 | 가2, 가4(크기에 따른 차이) |
| K 에서 클라이언트가 panfrost 를 받는가 llvmpipe 인가. Mir 가 dmabuf 를 내는가. 출력이 GBM 표면인가(아니면 프레임마다 전체 화면 CPU 복사) | 나0(C-06), 나1~나6 의 렌더러 이름, `WAYLAND_DEBUG=1` |
| PanVK v9 가 실기에서 도는가(지금까지 한 번도 안 돎) | 나0, 나2 |
| panfrost 클록 조절이 실기에서 도는가, 경계 위(962 MHz 이상)도 되는가 | 나0b, 나8 |
| H 에서 어느 고정이 먹는가(GED 하한 = 상한 / 디버그 길), GPU 전원이 내려갔다 와도 남는가 | 가6 의 되읽기 |
| K 에서 열 데몬이 돌고 CPU 목표 온도가 걸리는가(안 그러면 조건 B 를 시작하지 않음) | 나0 |
| Lomiri 가 창 없는 Wayland 클라이언트를 멈추거나 굶기는가 | 초당 기록의 프로세스 상태 |
| `AFBC_FEATURES` 값(AFBC 가 켜져 있는가), Mir 가 32x8 방식을 광고하는가, 클라이언트 창 버퍼의 실제 방식 | 나0, 나5 의 `WAYLAND_DEBUG=1` |
| H 의 안드로이드 합성기가 압축(COMPRESS)을 쓰는가, H 의 gralloc 이 AFBC 를 주는가 | 가0 의 `/sys/kernel/debug/dri/0/state` |
| K 의 셸 프레임 16.67 ms 가 Qt CPU / GPU / 커밋으로 어떻게 나뉘는가 | 비교 4, Qt 프레임 줄 |
| kmscube 가 390 MHz 에서 37 fps 였던 까닭(GPU 시간 / 커밋 / 넘김 기다림) | `…/scratchpad/kms-flip-check.sh`(K1 부팅) |
| 잡 넘겨주기의 실제 시간, 인터럽트와 일꾼이 도는 CPU | 나0, 비교 3 |
| GPU 부하 때 DRAM 단계가 H 와 K 에서 어디인가 | 가5, 나5, 비교 2 |
| 블롭이 `SKIP_CACHE_START/END` 를 쓰는가, 합성기에 우선순위를 주는가, 두 자리를 겹쳐 쓰는가, 계층 마스크와 힙 꼭대기는 | 가8(TL-01) |
| MTK 합성기가 수직 동기마다 한 프레임씩 차례로 내는가(H 의 "약 3 주사" 지연의 전제) | 240 fps 촬영 또는 present 펜스 시각 |
| 설치된 이미지의 Xwayland 선택지(포트 HEAD 는 `-shm` 이 H 에만: `gfx-mode-hwc.env:17`, 다시 읽음) | 가0, 나0 |
| vkmark 가 프레임마다 명령 버퍼를 다시 기록하는가(기록 비용이 점수에 보이는지를 정함) | vkmark 소스(빌더에서 읽기) |
| `mesa-vulkan-panvk-v9` 꾸러미의 빌드 선택(릴리스인가, assert 가 꺼졌는가) | 꾸러미 저장소(빌더에 없음) |
| Kraid 와 C 뒷단 가운데 v9 에서 어느 쪽이 나은가, Kraid 가 데스크톱을 맡길 만큼 안정한가 | GL-P7 |
| kbase 의 2 MiB 쪽이 이 빌드에서 켜져 있는가 | `/sys/kernel/debug/mali0` (H) |
| K 의 로그인 화면이 repowerd 의 올림을 받는가 | 나0 의 스레드 목록 |
| 소유자에게 물을 것: 여유의 숫자, 세 번째 부팅, uinput 으로 쓸기 넣기, 조건 C 를 회차에 넣을지, Electron 앱이 무엇인지, 조건 B 에서 DRAM 을 최고로 붙드는 것 | 회차 전 |

### 5.3 보고 사이에 어긋난 곳과 정리

- **Mir 의 dmabuf 주 장치(VK-01 대 C-06).** vk 보고는 "Mir 의 EGL 장치가 MediaTek 카드일 것"[guess]이라 present 마다 복사를 걱정했습니다. 소스에서는 렌더 능력이 없는 카드로 연 표시에 대해 Mesa 가 EGL 장치를 "짝이 되는 렌더 전용 장치"(panfrost)로 정합니다(`MESA/src/egl/drivers/dri2/egl_dri2.c:846-878`, 다시 읽음; 그 장치의 주 노드를 돌려줌 `MESA/src/egl/main/egldevice.c:361-365`, 다시 읽음). 그러면 주 장치는 panfrost 이고 복사 길은 타지 않습니다. 이미지의 Mir 는 26.0.8 의 EGL 을 쓰므로 기기 확인은 남깁니다(나0, 비교 7). VK-01 은 4절로 내렸습니다.
- **클라이언트 창 버퍼의 방식(GL-P2 대 compositor 7.1).** compositor 보고의 "16x16 을 먼저"는 목록 없이 고를 때의 길이고, 합성기가 목록을 줄 때는 선호 목록의 첫 일치가 뽑힙니다(다시 읽음). 선호 목록은 32x8 로 시작합니다. GL-P2 가 맞을 가능성이 높고 기기에서 버퍼의 실제 방식으로 확정합니다.
- **과제 글의 Xwayland 설명**은 반대였습니다(`-shm` 은 H 에만) [source: compositor, 다시 읽음]. X11 앱은 H 에서 llvmpipe 이므로 X11 앱을 "블롭 대 Mesa"로 비교하지 않습니다.
- **읽은 판이 다릅니다.** gl `278f599bfd4`, vk `c123acc4dcd`(읽는 동안 가지가 움직임), compositor·bench `f68fa3c`, 이미지의 GL 은 26.0.8. Mesa 줄 번호는 패치를 쓸 때 그 판에서 다시 잡습니다.
- **같은 일의 다른 이름**: K-06 = GL-P9 = C-04(셸 우선순위), VK-05 ⊂ KP-01(접점 1.6), K-05 = VK-07(잡 겹치기), GL-P1b = C-10(AFBC 화면 출력), VK-16 ⊂ B7(기기 쪽) + 따로(가짜 커널 쪽), GL-P1a ⊂ TL-02, VK-11 = MV-14, VK-10 = MV-09.

### 5.4 근거가 없어 작업에서 뺀 것 (알게 되면 다시 올림)

- "렌더 스레드 CPU 시간의 43% 가 커널"이라는 읽기: `…/scratchpad/k-round1/k-boot/lomiri-threads.txt` 의 두 칸이 사용자·시스템 틱인지 모릅니다 [guess]. 비교 4 가 답합니다.
- "kmscube 37 fps 는 DRAM 이나 커밋 경로 한계"라는 풀이 [guess].
- "H 는 프레임 시작에서 화면까지 약 3 주사, 그래서 K 의 포인터가 더 부드럽게 느껴짐" [guess: MTK 합성기 동작의 가정 위].
- 계층 마스크, 힙 꼭대기, `panfrost_overdraw_alpha` 가 블롭보다 느리다는 근거는 없습니다(코드가 다르거나 이상하다는 것뿐). GL-P11 에 묶어 블롭 기록 뒤로 미뤘습니다.
- 저장하는 MSAA 의 해소(VK-14), 층별 다시 그리기 6배: 블롭이 어떻게 하는지 모릅니다.
- glthread 10~30%, 넘겨주기 0.1~0.3 ms, 그리기당 0.3~1 µs, 잡 겹치기 5~25% 같은 크기 숫자는 모두 [guess] 라 순서를 정하는 데만 썼고 약속으로 쓰지 않습니다.

### 5.5 그 밖

- compositor 보고가 이 폴더의 `src/` 에 포트 고정 판의 Mir·qtmir·Lomiri 등을 받아 두었습니다(163 MB, 포트의 `host/build-debs.sh:182-288` 고정 값으로 다시 받을 수 있음). C-01·C-03 을 빌더에서 쓰기 시작하면 필요 없어집니다. 이 계획은 그 폴더를 건드리지 않았습니다.
- 회차 중 태블릿으로 보내거나 받는 것은 매번 크기를 말하고 허락을 받습니다. 쓸기 넣기와 세션 다시 띄우기는 소유자가 화면을 쓰지 않을 때, 먼저 알린 뒤에만 합니다. 소리 나는 단계는 없습니다.
