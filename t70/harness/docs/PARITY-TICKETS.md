# T70 Pro — 블롭 수준 맞추기 작업표 (PARITY-TICKETS)

작성 2026-12-02 아침. 기기는 만지지 않았습니다. 이 문서는 네 갈래 역분석 노트와 그 2차 검증, 그리고 밤사이 다른 작업이 남긴 기록을 한데 묶은 것입니다. 커밋·푸시는 하지 않았습니다.

읽은 것
- 블롭 노트(검증 절 포함): `<scratchpad>/blob/notes/` 의 `vulkan-caps.md`, `gles-caps.md`, `job-construction.md`, `secure-path.md`, `kbase-capture.md`
- 구현 기록: `<scratchpad>/k-video-l1-impl/` 의 `kernel-overlay-followups.md`, `mir-kms-passthrough.md`, `qtmir-kms-video.md`, `secure-blit-service.md`, `media-hub-v4l2.md`, `DEVICE-READS.md`
- 계획: `<scratchpad>/k-video-l1-plan.md`, `gsts-plan.md`, `k-vulkan.md`, `panvk/NIGHT-PLAN.md`(같은 폴더)
- `<scratchpad>` = 이 문서를 쓴 맥 세션(`cbb5138b-3f05-4c76-9992-ee878d055518`)의 임시 작업 폴더(`/private/tmp/claude-501/` 아래). 재부팅이나 정리 때 지워질 수 있습니다.
- 빌더 작업 트리의 가지 끝(읽기만): `~/src/wt/*`

표시
- **[증명]** 블롭 주소·상수 또는 소스 줄로 확인되고 2차 검증도 통과한 것
- **[추론]** 구조로 미루어 본 것. 기기에서만 확정됨
- **[반박됨]** 2차 검증이 틀렸다고 한 것. 이 문서에서는 빼거나 고쳐 적음
- **[이미 있음]** 밤사이 다른 작업이 코드로 만들어 둔 것. 새로 짜지 말고 검수·합치기·빌드만 하면 됨
- 우선: **P0** = 이번 주(L1 마감 12-05, 첫 기기 회차)에 꼭 필요 / **P1** = 순정 수준에 필요 / **P2** = 있으면 좋음·조건부
- 품: 시간·일은 숙련자 한 명 기준 어림값. 노트끼리 어긋나는 곳은 어긋난다고 적었습니다.

사용자 우선순위(기억 기록): Widevine L1 > 하드웨어 영상 디코딩 > Vulkan.

---

## 1. 한 장 요약

### 1.1 블롭에는 있고 열린 드라이버(v9)에는 없는 것 — Vulkan

블롭 [증명]: Vulkan 1.3.303, instance 확장 7개, G57 에서 device 확장 141개. PanVK v9(`panvk-v9` `f68fa3c`)는 확장을 더 많이 내지만(차이표의 개수 52·17·23 은 2차에서 다시 세지 않음) 아래가 빠져 있습니다.

| 빠진 것 | 블롭 값 | PanVK v9 지금 | 티켓 |
|---|---|---|---|
| transform feedback (+ primitives generated query) | 스트림 1, 버퍼 4 | 없음(CSF 에도 없음) | MV-03 |
| geometryShader | 출력 정점 256, 호출 32 | 숨김(`PAN_ARCH != 9` + drirc 기본 꺼짐) | MV-04 |
| tessellationShader | 단계 64, 패치 32 | 모든 세대에서 없음 | MV-08 |
| 타임스탬프 질의, calibrated timestamps | 76.9ns, 64비트 | 커널 1.2 + Mesa 조건(v10 이상) | KP-01, MV-06 |
| shaderFloat16 | 참 | 거짓(v10 이상 조건) | MV-05 |
| 메모리 종류 LAZILY_ALLOCATED, HOST_CACHED | 3종(+보호) | 2종. CACHED 는 Mesa 에 이미 있고 커널만 필요 | MV-07, KP-01 |
| protectedMemory, 보호 큐·heap | 속성 조건부(이 기기는 켜짐) | 없음(커널에도 없음) | KP-04, MV-13 |
| 작은 것: rasterization order attachment access, EDS3 provoking vertex, 정점 입력 32/32, 큐 2개, rgba10x6, device_fault 등 | 있음 | 없음 | MV-11 |

**블롭에도 없는 것**(순정 수준 판정에서 뺌, DXVK·Zink 목표로 따로 관리 → MV-10): multiDrawIndirect, drawIndirectCount, fillModeNonSolid, multiViewport, textureCompressionBC(BC 16종 모두 미지원), shaderClip/CullDistance, pipelineStatisticsQuery, vertexPipelineStoresAndAtomics, samplerFilterMinmax, conditional rendering, multi draw. 앞선 기기 기록의 `fillModeNonSolid=1`·`shaderClipDistance=1` 은 블롭이 아니라 감싸개 ICD 값입니다 [증명].

### 1.2 블롭에는 있고 열린 드라이버(v9)에는 없는 것 — OpenGL ES / EGL

블롭 [증명]: GLES 3.2 / GLSL ES 3.20 / ES-CM 1.1, GLES2·3 문맥 확장 109개(조건에 따라 107~109), 압축 형식 69개(ETC1·ETC2/EAC·ASTC 2D/3D·팔레트, BCn 없음), OpenCL 3.0. panfrost v9: GLES 3.1, 확장 143개. 공통 83, 블롭에만 26, Mesa 에만 60.

| 빠진 것 | 왜 빠졌나 | 티켓 |
|---|---|---|
| GLES 3.2, AEP, cube map array 의 ES 이름 | geometry·tessellation 셰이더 둘뿐 [증명: `version.c:530-552`] | GL-02, GL-03 |
| v9 간접 그리기가 CPU 흉내(GPU 정지) | `util_draw_indirect` 사용. 블롭은 GPU 도우미 잡 | GL-01 |
| timer query, shader clock | 커널 panfrost uAPI 1.2. Mesa 는 손댈 것 없음 | KP-01 |
| 문맥 우선순위 HIGH·LOW | 이름은 나오고 MEDIUM 만 됨(커널 1.5 필요) | KP-01 |
| EGL 견고성 문맥 | Mesa 조건이 v10 이상 | GL-05, KP-03 |
| 보호 콘텐츠 확장 3개 | 커널 보호 모드 없음 | KP-04, GL-10 |
| 전역 비상수 초기값, ARM framebuffer fetch depth/stencil, 3D ASTC 연결, 배열 레이어 4096 | 작은 구현 빈칸 | GL-06~09 |
| ASTC decode mode 판정 비트 | Mesa 가 v7~v9 에서 자기 genxml 과 다른 비트를 봄 | GL-04 |
| OpenCL | 이미지에 없음 | GL-11(조사만) |

성능 쪽으로 블롭이 하고 우리가 안 하는 것 [증명: 블롭 도우미 프로그램 표 158개]: GPU 도우미 잡으로 뒤 잡을 고쳐 쓰기(간접 그리기·계산, CPU 되읽기 없음), CRC(바뀌지 않은 타일 건너뛰기), 파일럿 셰이더(유니폼 식 미리 계산). → GL-01, MV-09, MV-14.

### 1.3 보호 영상(Widevine L1) 표시 절차 — 10줄

1. 보안 디코더(`c2.mtk.*.decoder.secure`, 호스트 컨테이너)가 `mtk_svp_region-aligned` heap 에 블록 NV12 로 풉니다(H 와 같음).
2. Waydroid hwcomposer 는 보호 층을 자기 subsurface(화면 프레임 아래)에 두고 그 dma-buf 를 linux-dmabuf 로 넘깁니다. CPU 매핑·GPU 가져오기는 하지 않습니다.
3. Mir(패치 4006)는 `/proc/self/fdinfo/<fd>` 의 `exp_name` 이 보안 heap 이름이면 보호 버퍼로 보고 EGL 가져오기를 아예 시도하지 않습니다(Mali 노드에 IOMMU 가 없어 가져오기가 성공할 수도 있으므로 "실패에 기대지 않음").
4. qtmir 는 그 자리에 투명 구멍(혼합 없이 알파 0)을 그리고 화면 넘기기 직전에 `place_below(요소, 놓임)` 을 부릅니다.
5. Mir atomic-kms 싱크(4007·4013)는 변환기 모듈(secure-video-blit: MDP, 보안→보안)에 "화면에 놓일 크기·방향"의 한 평면 버퍼(XBGR/XRGB8888 또는 YUYV)와 완료 펜스를 받습니다. 평면 확대·축소는 커널이 거절하므로 크기는 MDP 가 맞춥니다. OVL 은 NV12 를 못 읽습니다(가지 밖 커널은 거절 없이 RGB565 로 잘못 읽음).
6. GEM 으로 바꾸기: `drmPrimeFDToHandle`(커널 가지 `t70pro-kms-secure` 필요. `e6ec722` 전에는 이 기기에서 한 번도 안 돌았음) — 또는 순정 HWC 가 쓰는 사설 ioctl `0xC008644B {fd, 0}`(3번을 통과한 fd 에만). 프레임버퍼는 한 평면, modifier 0, `offsets[0]=0`, 폭·높이·피치를 dma-buf 크기와 맞춰 봅니다.
7. 한 번의 원자적 커밋: 평면 0(아래) = 보안 프레임버퍼, SRC 크기 = CRTC 크기, `IN_FENCE_FD` = MDP 펜스, YUYV 면 `COLOR_ENCODING`/`COLOR_RANGE`(없으면 `DATASPACE` 를 **매 커밋** 다시), 혼합 None. 평면 1(위) = 셸 화면 ARGB8888, `pixel blend mode` = Pre-multiplied(기본값이 None 이라 꼭 넣어야 구멍이 뚫림). 먼저 TEST_ONLY, `-EBUSY` 는 다시 시도.
8. 커널이 스스로 CRTC 를 보안 모드로 바꿉니다(보안 GCE 스레드 → GenieZone 이 핸들을 주소로 바꿈 → OVL 층 도메인 SVP). 사용자 공간 데몬은 필요 없습니다. `9b8ff16` 이 없으면 "이번 커밋에 든 평면"만 보므로 보안 평면을 매 커밋 다시 싣고 화면을 끄기 전에 먼저 내려야 합니다.
9. 끝낼 때: 한 커밋으로 평면 0 을 셸 화면으로 바꾸고 평면 1 을 끕니다. 프레임버퍼·핸들·원본 버퍼는 화면에서 내려갈 때까지 살려 두고, 평면에 올린 채로 `RMFB` 하지 않습니다.
10. 절대 하지 않는 것: `LYE_IDX` 가 0 이 아닌 커밋, NV12/P010 프레임버퍼, 평면 2 이상, modifier 의 보안 비트, 보호 버퍼의 mmap·GETFB2·내보내기·GPU 가져오기. 화면 캡처는 구조상 검정으로 나옵니다. Vulkan·EGL 의 보호 메모리는 **보호 영상을 평면으로만 보내는 한** 필요 없습니다 [추론: 순정은 `ro.surface_flinger.protected_contents=true` 로 GPU 보호 합성도 열어 둠].

### 1.4 지금 상태 한눈에

| 영역 | 상태 | 막고 있는 것 |
|---|---|---|
| 보안 평면 커널 | [이미 있음] `t70pro-kms-secure` 끝 `29ce53f`(기준 `7a0cb7a` 위 18커밋). 컴파일 확인만, 푸시 전 | 공유 가지 `t70pro`(`b99fd38`)와 합친 전체 빌드, 뒤늦게 들어온 3커밋 검수 |
| Mir·qtmir | [이미 있음] Mir `t70pro-kms-l1` `5f90ea3`(패치 4006~4008, 4011~4013), qtmir `t70pro-kms-video` `68ea22fc`(t70pro10). 푸시 전 | 둘을 함께 빌드·실행해 본 적 없음, K 세션 환경 값 |
| 보안 MDP 변환 서비스 | [이미 있음] `secure-video-blit` `0ca84c6`. 호스트 쪽 시험 통과, Soong 빌드 안 함 | 저장소 만들기, halium-16 빌드, 벤더 라이브러리를 HWC 밖에서 부르는 첫 실행 |
| 우분투 앱 하드웨어 디코딩 | [이미 있음] media-hub `dc73c56`, 포트 `kms-video` `a1b0770`. 푸시 전 | 포크 저장소 만들기(먼저 올리지 않으면 `build-debs.sh` 가 멈춤) |
| Waydroid K 판 보호 층 | K 판 이미지(Mesa)는 빌드만 됐다고 기록돼 있음. 보호 층 전달은 요청 단계(이번에 그 저장소는 읽지 않음) | hwcomposer 의 linux-dmabuf 보호 층, MTK 할당기가 kbase 없이 도는지 |
| 커널 panfrost uAPI | [이미 있음] 1.3→1.6 되가져오기 17커밋(`2546025c8`, `.minor = 6` 확인). 커밋별 모듈 빌드만 | 전체 Kleaf 빌드, 이미지에 넣기 |
| PanVK v9 기능 | 기반 1단계(`feat/jm-draw-core`, 6커밋) 진행 중 | 기반 2~4단계, 그 위의 XFB·GS |
| kbase 잡 기록기 | [이미 있음] `t70pro-kbase-capture` 3커밋. 커널 쪽은 실행 미확인 | 도구 결함 2개(회차를 버리게 만드는 것), Kleaf 빌드 |

### 1.5 검증에서 반박되어 빼거나 고친 것 (옛 제안을 그대로 따르면 안 되는 곳)

| 옛 주장·제안 | 판정 | 이 문서에서 |
|---|---|---|
| "Bifrost JM 경로(`jm/panvk_vX_cmd_draw.c` 1506–1709)의 GS 접착 코드를 v9 로 옮긴다" | [반박됨] 그 줄은 간접 그리기. GS 접착 코드는 `csf/` 에만 있음 | MV-04 를 "CSF 순서를 JM 잡 사슬로 새로 짜기"로 바꾸고 품을 다시 잡음. XFB 를 먼저 |
| "JM 에는 간접 그리기가 없어 옛 `pan_indirect_draw.c` 방식이나 CPU 되읽기가 필요" | [반박됨] `libpan/draw_helper.cl:634-` 에 v9 도우미가 이미 있음 | GL-01·GL-02 는 그 도우미를 쓰는 일로 |
| "upstream PanVK 가 v9 를 빼 두었다" | [반박됨] upstream 에는 v9 자체가 없음. `PAN_ARCH != 9` 는 우리 가지 것 | MV-04 |
| "tessellation 접착 코드가 전혀 없음" | 일부 틀림. CSF 에 미완성 준비 코드가 있음(JM 에는 없음) | MV-08 |
| "HOST_CACHED 메모리 종류는 Mesa 작업" | [반박됨] Mesa 에 이미 있음(`panvk_physical_device.c:246-277`), 커널만 | MV-07 은 LAZILY 만 |
| "커널이 1.2 라 `EGL_IMG_context_priority` 가 빠진다" | [반박됨] 이름은 나오고 MEDIUM 만 됨 | KP-01 의 효과를 "HIGH·LOW 가 먹게"로 |
| "`EGL_NV_context_priority_realtime` 조건의 30 은 Android API 단계" | [반박됨] kbase UK 부판 번호(11.30). 순정(11.46)에서 노출됨 | 요약에 반영 |
| "컴퓨트 작업 그룹 크기는 블롭과 Mesa 가 같은 원천" | [반박됨] 블롭 `THREAD_MAX_BARRIER_SIZE`, Mesa `THREAD_MAX_WORKGROUP_SIZE` | 기기에서 두 값 다 읽음(TL-02) |
| "Mesa 에 3D 블록 ASTC 형식이 없음, 품 큼" | [반박됨] 형식은 다 있고 상태 추적기 연결만 없음 | GL-07 품 작음~중간 |
| "Tiler Context 192바이트 뒤 +192/+216 을 하드웨어가 쓸 수 있으니 v9.xml 크기를 늘리자" | [반박됨] `gpu_td td[2]` 의 둘째 원소 | 티켓 없음. 기록 질문만 "타일러 서술자가 왜 둘인가" |
| "잡 +0x68 은 이름 없는 칸" | [반박됨] Scissor | 티켓 없음 |
| "블롭은 그리기 N개를 계산 잡 하나로 묶는다 → 우리도 묶자" | 구조만 증명, 실제로 묶는지는 미증명. 우리 트리는 `assert(drawCount == 1)` | 다중 간접 그리기 기능(MV-10)이 먼저. 묶기 티켓 없음 |
| "수 0 이면 도우미가 Null 잡으로" 일반화 | 분리 경로·계산 간접에서만 증명 | MV-01 메모 |
| 블롭 `DISPATCH_INDIRECT` 의 task increment 식 | 블롭 안에서도 서로 어긋남(9비트×3 대 10비트×3) | 베끼지 않음(MV-12) |
| 1차 도우미 덤프(`disasm/helpers/*.va`) | 마지막 명령어 빠짐, id 한 칸 밀림 | `disasm/helpers-full/` 만 볼 것(TL-06) |
| "HWC 가 modifier 로 보안을 표시하고 커널은 GEM 의 sec 만 본다" | [반박됨] 이 커널에서 HWC 는 modifier 를 안 넣고, MT6789 에서는 modifier 비트 1 이 GEM 을 보안 표시함 | 절차는 "modifier 는 늘 0". 커널 `29ce53f` 가 비트를 무시하게 함 |
| "K1·K2·K3·K6 커널 수정을 새로 만든다" | [이미 있음] `9b8ff16`, `a6467d4`, `dbd81d1` | KD-01(검수·합치기) |
| 보호 확인 시험: 보호 fd 의 mmap 시도, 재생 중 CWB 캡처, 보통 모드 GPU 로 SVP 읽기 | 규칙 위반으로 뺌 | 회차에서 뺌(4절) |
| "쪽 이주가 켜져 있을 수 있음" | [반박됨] kleaf 빌드 기본은 꺼짐 | `status` 한 줄만 확인 |
| "Vulkan 보호 메모리는 L1 에 필요 없다" | 불확실 | 조건을 붙여 적음(1.3 의 10번) |
| "G57 에는 광선 추적 확장이 안 나온다", "`jit_memory_region` 이 커널 IS_SIZE 꼴" | 불확실 | 기기 확인 항목으로만 |

---

## 2. 티켓

적는 순서: 제목 / 왜(누가 쓰나) / 자리 / 할 일 / 확인(기기 없이 · 기기에서) / 품 / 우선 / 의존.
Mesa 쪽 "기기 없이" 확인의 공통 틀은 빌더 `/home/builder/src/wt/mesa-feat` 의 `build.sh`, `test.sh`(12/12), `smoke.sh`("ALL OK"), `run-shim.sh <빌드> '<dEQP 글롭>'`(기준 `baseline.txt`: Pass 929, Crash 173 보다 나빠지지 않을 것), `run-shim.sh --trace`(pandecode 오류 없음)입니다. shim 은 GPU 일을 실행하지 않으므로 그림·계산 결과는 전부 "기기에서"입니다.

### (a) PanVK / Mesa 기능 — MV

**MV-01 · P0 · v9 그리기 기반 4단계 합치기 (jm-draw-core → jm-gpu-params → jm-poly-chain → jm-query-core)**
- 왜: 아래 XFB·GS·TS·질의·GL 간접 그리기가 모두 같은 파일을 고칩니다. 기반 없이 시작하면 서로 덮어씁니다.
- 자리: 빌더 `~/src/wt/mesa-feat/wt/jm-draw-core`(가지 `feat/jm-draw-core`, `f68fa3c` 위 6커밋 `d3951c3`…`23b2fc1`). 파일 `src/panfrost/vulkan/jm/panvk_vX_cmd_draw_valhall.c`, 새 `jm/panvk_cmd_jobs.h`, `src/panfrost/libpan/jm_patch.h`, `jm/panvk_vX_cmd_dispatch.c`. 순서와 내용은 `panvk/NIGHT-PLAN.md` 2절.
- 할 일: 1단계 검수(기능 변화가 없어야 함: 기준 빌드와 pandecode 잡 종류 집계가 같을 것) → 2단계(GPU 쪽 인자 고치기 일반화) → 3단계(렌더 배치 안의 계산 잡, poly 사슬, `wls.size` 덮어쓰기 결함, 같은 잡 두 번 넣기 결함) → 4단계(질의 틀). 블롭에서 가져올 사실 [증명]: (1) 넘침 깃발이 있는 GPU 쪽 할당기 = 64바이트 정렬 원자 덧셈, 깃발 1 = 이미 가득·2 = 이번 요청이 안 들어감, 넘치면 해당 잡을 Null 로, 실패해도 used 를 되돌리지 않음 (2) 블롭은 잡 앞 꼬리표에 원래 종류를 적어 두고 다시 낼 때 되살림. 우리 `jm/panvk_vX_gpu_queue.c:46-60` 은 앞 16바이트와 타일러 서술자만 되돌리므로, "조건에 따라 Null 로만 바꾸는" 도우미는 다시 제출에서 깨집니다. 도우미가 참일 때도 원래 종류를 되쓰게 할 것.
- 확인: 기기 없이 — 공통 틀 + `dEQP-VK.draw.renderpass.{simple_draw,indexed_draw,indirect_draw,instanced}.*`, `dEQP-VK.multiview.masks.*`. 기기에서 — `run-on-device.sh` 전체(특히 `deqp-draw` 643건)에서 1단계 전후 결과가 같을 것.
- 품: 1단계 남은 검수 2~4시간. 2~4단계 12~20일(`gsts-plan.md` 4절의 "v9 공용 기반").
- 의존: 없음.

**MV-02 · P0 · 간접 그리기의 인스턴스 속성 오프셋이 다시 제출 때 두 번 더해지는 결함**
- 왜: 같은 명령 버퍼를 두 번 내는 앱(엔진의 미리 녹음한 명령 버퍼)에서 인스턴스 그리기가 틀어집니다. 소스 읽기로 찾은 결함 후보이고 실행으로 확인한 것은 아닙니다(두 노트가 따로 같은 곳을 지목).
- 자리: `src/panfrost/libpan/draw_helper.cl` 의 `panlib_patch_instance_attribs()`(`*offset += first_instance * stride`), `jm/panvk_vX_gpu_queue.c:46-60`, `jm/panvk_vX_cmd_draw_valhall.c:1030-1082`.
- 할 일: (1) 바로 고침 — 원래 오프셋 표를 따로 두고 매번 `기준 + firstInstance×stride` 를 새로 씀. (2) 실험 — 블롭처럼 `firstInstance` 를 Malloc Vertex 잡 +40(Primitive 의 Instance offset 칸)에 그대로 쓰고 속성 반복문을 없앨 수 있는지. 블롭은 이 칸을 잡 종류 11(Malloc vertex)에서만 씁니다 [증명]. 하드웨어 칸이 나눗수 속성·`gl_InstanceIndex` 에 어떻게 작용하는지는 시험으로만 압니다.
- 확인: 기기 없이 — 도우미 함수 본문을 C 로 떼어 두 번 실행해도 값이 같은지 보는 작은 시험(shim 은 도우미를 실행하지 않음). 기기에서 — `pvk-smoke`(같은 프레임을 두 번 제출)의 첫째·둘째 결과 비교, `dEQP-VK.draw.renderpass.indirect_draw.*`, `dEQP-VK.draw.renderpass.instanced.*`.
- 품: (1) 4~8시간, (2) 1~2일.
- 의존: MV-01 의 1·2단계(같은 파일).

**MV-03 · P0 · transform feedback (`VK_EXT_transform_feedback`) + `VK_EXT_primitives_generated_query`**
- 왜: 블롭 수준의 핵심 빈칸. ANGLE(GLES 3.0 이상), Zink GL 3.0, DXVK, Android 요구 [추론].
- 자리: 새 파일(`jm/` 아래) + `src/panfrost/vulkan/panvk_vX_shader.c`(`ro_to_rw_poly` 처리), `panvk_vX_physical_device.c` 확장 표. 참고는 `olivia/mesa` 의 `panvk/xfb-queries` 가지(`71b0ce77`, `03c7ded5`, `4ef5684a`, `ff58a09b`, `539be5fc`, `6540cafa`). MR !43359 는 다른 설계라 따르지 않음(NIGHT-PLAN 사실 6).
- 할 일: `src/poly` 경로로 구현(통과 GS → 개수 세기 → 접두합 → 내보내기). 알릴 값은 블롭과 같게: 스트림 1, 버퍼 4(나머지 속성 값은 `vulkan-caps.md` 14.2). 블롭 구조에서 참고할 것 [이름·리플렉션까지만 증명, 실행 순서는 추론]: 출력 수가 고정이면 접두합을 건너뛰는 지름길, 빠른 길 = "속성 → 속성 복사" 계산 잡 하나. 끝나면 생성 프리미티브 질의는 같은 잡에서 개수만 셈.
- 확인: 기기 없이 — `panvk_enable_gs_xfb=true` 로 `dEQP-VK.transform_feedback.simple.*`(7,899건이라 `FRACTION=` 으로 표본)가 Crash·assert 없이, pandecode 통과. 기기에서 — `dEQP-VK.transform_feedback.*`, kbase 기록 7번(`xfb`)의 블롭 사슬과 대조.
- 품: 10~15일, 생성 프리미티브 질의는 그 뒤 3~5일 더.
- 의존: MV-01 의 3·4단계.

**MV-04 · P0 · v9 에서 geometryShader — CSF 순서를 JM 잡 사슬로 새로 짜기**
- 왜: GLES 3.2·AEP(순정이 선언), Zink GL 3.2, DXVK. 블롭도 하드웨어 GS 가 아니라 계산 잡 사슬입니다(프로그램 이름·단계 [증명], 순서는 [추론]).
- 자리: 본보기 `src/panfrost/vulkan/csf/panvk_vX_cmd_draw.c` 463–586, 772–893, 3386–3577. 새 사슬은 `jm/` 의 새 파일. `src/panfrost/libpan/geometry.cl` 의 `#if PAN_ARCH >= 10`(`panlib_unroll_restart`, `panlib_gs_setup_indirect`)에 v9 판이 필요. 노출 조건 `panvk_vX_physical_device.c:36-42`(`PAN_ARCH != 9`)와 drirc `panvk_enable_gs_xfb`(기본 False, `panvk_drirc_gen.py:39-42`).
- 할 일: 정점 셰이더를 계산으로 → GS 계산 → 색인·개수 → v9 간접 그리기 도우미로 그리기. 셰이더 쪽 준비(`poly_nir_lower_gs`)는 세대 구분이 없어 그대로 씁니다. 목표 한계 256/32. 기기 dEQP 가 통과한 뒤 drirc 기본값을 바꿀지 결정(9 조건만 지워서는 기본 상태에서 안 나옴).
- 확인: 기기 없이 — `dEQP-VK.geometry.*` 가 Crash 없이, pandecode 통과. 기기에서 — 같은 묶음 통과, kbase 기록 5번(`gs`)과 잡 구성 대조.
- 품: **다시 잡아야 함.** 옛 "4–8주"는 '옮기기' 전제라 근거가 없어졌습니다. `gsts-plan.md` 는 XFB+GS 를 합쳐 25~40일로 봅니다. XFB 뒤 15~25일로 두고 기반 3단계가 끝나면 다시 어림.
- 의존: MV-01 의 3단계, MV-03(정점 단계를 계산 잡으로 돌리는 부분이 겹침).

**MV-05 · P1 · v9 에서 shaderFloat16**
- 왜: 모바일 게임의 mediump, 블롭은 참.
- 자리: `src/panfrost/vulkan/panvk_vX_physical_device.c:403`(`PAN_ARCH >= 10` → 9).
- 할 일: 조건 완화, 컴파일러 결함이 나오면 고침.
- 확인: 기기 없이 — `dEQP-VK.spirv_assembly.instruction.*float16*`, `dEQP-VK.glsl.*precision*` 에서 컴파일러 assert 없음. 기기에서 — 같은 묶음 통과.
- 품: 3~5일(+결함 수정). 의존: 없음.

**MV-06 · P1 · 타임스탬프 질의(v9)** — KP-01 과 **같은 이미지에** 넣을 것
- 왜: 프레임 측정, Zink·ANGLE 의 timer query. 커널만 올리면 `calibrated_timestamps` 이름은 나오는데(`panvk_vX_physical_device.c:58-59,156-157` 은 세대 조건이 없음) `timestampComputeAndGraphics`·`timestampPeriod`(1046–1049)·큐의 `timestampValidBits` 는 v10 조건이라 어긋납니다.
- 자리: `src/panfrost/vulkan/jm/panvk_vX_cmd_query.c`(`CmdWriteTimestamp2` 가 `panvk_stub()`), 위 줄들.
- 할 일: v9 `WRITE_VALUE` 잡의 System Timestamp(종류 2)로 기록, 조건을 `gpu_can_query_timestamp` 로. 블롭 값 [증명]: 주기 76.9ns(13MHz = `CNTFRQ_EL0`/1000), 64비트.
- 확인: 기기 없이 — 잡 덤프에 WRITE_VALUE 종류 2. 기기에서 — `dEQP-VK.pipeline.monolithic.timestamp.*`, `dEQP-VK.query_pool.*`.
- 품: 3~5일. 의존: MV-01 의 4단계, KP-01.

**MV-07 · P1 · 메모리 종류 LAZILY_ALLOCATED**
- 왜: MSAA 임시 첨부가 실제 메모리를 안 먹게(타일러 특성). 블롭은 종류 3개.
- 자리: `src/panfrost/vulkan/panvk_physical_device.c:246-277`, `panvk_device_memory.c`. (HOST_CACHED 는 같은 자리에 이미 있고 커널 1.6 이면 켜짐 → KP-01)
- 확인: 기기 없이 — shim `vulkaninfo` 의 메모리 종류, `dEQP-VK.memory.*` Crash 없음. 기기에서 — 같은 묶음, MSAA 장면의 메모리 사용량.
- 품: 5~10일. 의존: 없음.

**MV-08 · P1 · tessellationShader**
- 왜: GLES 3.2·AEP, DXVK 기능 수준 11_0, Zink GL 4.0.
- 자리: `src/panfrost/vulkan/panvk_vX_shader.c`(2741·2748, assert 3421·4008), CSF 의 미완성 준비 코드 `csf/panvk_vX_cmd_draw.c` 535–586(JM 에는 없음), `src/poly/nir/poly_nir_lower_tess.c`, `src/poly/tessellator.h`. 참고 Honeykrisp `src/asahi/vulkan/hk_cmd_draw.c`.
- 할 일: MV-04 의 사슬 위에 얹음. EDS2 PatchControlPoints, EDS3 TessellationDomainOrigin 도 함께. 한계 64/32. 블롭이 화면 밖 패치를 경계 상자로 버리는 것(`bbox_test_enabled`)은 나중 최적화.
- 확인: 기기 없이 — `dEQP-VK.tessellation.*` Crash 없음. 기기에서 — 통과, kbase 기록 6번(`tess`) 대조.
- 품: 노트끼리 어긋남 — 20~30일(`gsts-plan.md`) 대 2~3달(`vulkan-caps.md`). GS 가 끝난 뒤 다시 어림.
- 의존: MV-04.

**MV-09 · P1 · CRC(바뀌지 않은 타일 건너뛰기) 켜기**
- 왜: 성능·전력(화면 대부분이 안 바뀌는 UI). 블롭은 씀.
- 자리: `src/panfrost/lib/pan_desc.c`(v9 FBD). 필요한 것은 FBD 워드 12 의 비트 28~31(Empty Tile Read/Write, CRC Read/Write Enable — v9.xml 에 이름 있음)과 ZS CRC Extension 의 CRC 버퍼뿐 [증명].
- 할 일: 처음에는 CPU 쪽 유효 추적(화면 전체를 그린 프레임 뒤에만 읽기 허용). 블롭의 GPU 쪽 유효 추적(CRC 버퍼 앞 64바이트 + 파일럿)은 나중. 비트 식은 `job-construction.md` 12.1 의 V10.
- 확인: 기기 없이 — `--trace` 덤프의 FBD 비트와 CRC 확장. 기기에서 — 부분 갱신 장면에서 낡은 타일이 남지 않는지, vkmark·glmark2 점수.
- 품: 3~5일. 의존: 없음.

**MV-10 · P1 · "블롭을 넘는" 항목을 별도 목표로 분리**
- 왜: `NIGHT-PLAN.md` 는 `mdi`·`cond-render`·`robustness2` 를 P0 로 두었는데, 이들은 블롭에도 없습니다. 순정 수준 판정과 DXVK·Zink 목표를 섞으면 "언제 순정 수준인가"가 흐려집니다.
- 자리: `panvk/NIGHT-PLAN.md` 3절 표, `gsts-plan.md` 1.5·1.6절.
- 할 일: 표에 "블롭에 없음" 열을 달고 판정에서 뺌. 대상: multiDrawIndirect/drawIndirectCount, BC 형식, fillModeNonSolid, clip/cull distance, multiViewport, conditional rendering, robustBufferAccess2. BC 는 기기의 `TEXTURE_FEATURES_0` 값(TL-02)을 본 뒤 하드웨어/흉내 결정. 조건부 렌더링을 Null 바꿔치기로 만들 때는 MV-01 의 "다시 제출 때 종류 되살리기"를 먼저.
- 확인: 문서 일.
- 품: 표 손질 1시간. 기능 자체는 각 계획의 어림(다중 간접 5~10일 등). 의존: 없음.

**MV-11 · P2 · 작은 항목 묶음**
- 왜: 블롭이 내는 작은 기능들. ANGLE 의 framebuffer fetch, Zink, DXVK 의 입력 슬롯 32개.
- 자리·할 일: `panvk_vX_physical_device.c:216` rasterization order attachment access 를 v9 에(5일), EDS3 ProvokingVertexMode(배치 쪼개기, 3~5일), shaderOutputViewportIndex(1~2일), `panvk_cmd_draw.h:31` `MAX_VBS` 16 → 32 와 동적 버퍼 32/32(5일), rgba10x6, device_fault·frame_boundary(각 1~3일).
- 확인: 해당 dEQP 묶음을 shim(Crash 없음) → 기기(통과).
- 품: 합쳐 15~20일. 의존: MV-01.

**MV-12 · P2 · 계산 간접(dispatch indirect) v9 도우미 대조**
- 왜: 블롭은 작업 그룹 수가 0 인 간접 계산을 GPU 에서 Null 잡으로 바꿉니다 [증명]. 우리 v9 길이 같은 경우를 다루는지 확인.
- 자리: `src/panfrost/libpan/indirect_dispatch.cl`(v9 길), `jm/panvk_vX_cmd_dispatch.c`.
- 할 일: 곱이 0 이면 잡을 Null 로 바꾸는지, 셰이더가 읽는 `NumWorkGroups` 를 쓰는지만 블롭과 대조. task increment 는 우리 `calculate_task_axis_and_increment` 를 쓰고 블롭 식은 옮기지 않음.
- 확인: 기기에서 `dEQP-VK.compute.pipeline.indirect_dispatch.*`(특히 `empty_command`).
- 품: 1일. 의존: MV-01.

**MV-13 · P2(조건부) · PanVK 보호 메모리(`protectedMemory`, 보호 큐 비트, 보호 메모리 종류)**
- 왜: 보호 영상을 Vulkan 으로 합성해야 할 때만. 블롭은 속성 `ro.vendor.mtk_sec_video_path_support=1` 이고 보호 heap 크기(기본 100MiB)가 0 이 아니면 냅니다 [증명].
- 자리: `src/panfrost/vulkan/panvk_vX_physical_device.c:391`(지금 false), 메모리 종류·큐·스왑체인, `src/panfrost/lib/kmod`.
- 할 일: KP-04 의 커널 표시를 pan_kmod 로 잇고 보호 heap 에서만 잡는 메모리 종류를 더함. 보호 버퍼를 읽는 길은 만들지 않음.
- 확인: 기기 없이 — shim `vulkaninfo`, `dEQP-VK.protected_memory.*` Crash 없음. 기기에서 — 같은 묶음(결과는 평면으로만 봄).
- 품: 20일 이상. 의존: KP-04(소유자 결정).

**MV-14 · P2 · 파일럿 셰이더(유니폼에만 달린 식을 그리기당 한 번 미리 계산)**
- 왜: 성능 후보. 블롭은 씁니다(실행 구조 [증명], 뜻은 문자열에서 미룬 [추론]). Mesa 에 대응 기능 없음.
- 자리: `src/panfrost/compiler/bifrost`(새 패스), `src/panfrost/libpan`.
- 할 일: 지금은 기록만. kbase 기록에서 그리기당 표 항목 수(실제로 얼마나 붙는지)를 먼저 봄.
- 확인: 기기에서 — 부팅 A 의 기록(TL-04 의 완료 시점 훅이 있어야 고쳐진 잡이 보임).
- 품: 구현은 15일 이상. 의존: MV-03·04·08 뒤, TL-04.

### (b) panfrost GLES — GL

**GL-01 · P0 · v9 간접 그리기를 GPU 도우미로 (CPU 흉내 제거)**
- 왜: 지금 `util_draw_indirect` 가 GPU 를 세우고 CPU 로 풉니다. 간접 그리기를 쓰는 모든 GLES 3.1 앱의 성능, 그리고 GL 쪽 GS 의 전제. 블롭은 GL·Vulkan 이 같은 도우미 표를 씁니다 [증명].
- 자리: `src/gallium/drivers/panfrost/pan_cmdstream.c:3573`(`panfrost_draw_indirect`), `pan_jm.c`. 쓸 것은 `src/panfrost/libpan/draw_helper.cl` v9 구역(MV-01 뒤에는 `jm_patch.h`).
- 할 일: PanVK 와 같은 도우미(Malloc Vertex 잡 고치기 + 수 0 이면 Null)를 GL 의 그리기 내기에 연결.
- 확인: 기기 없이 — shim 에서 `PAN_MESA_DEBUG=trace` 로 간접 그리기를 내는 작은 프로그램(기록 도구의 `test/gles-smoke.c` 를 넓힘)의 사슬에 도우미 계산 잡이 앞서는지, `meson test --suite panfrost`. 기기에서 — `dEQP-GLES31.functional.draw_indirect.*`(지금 기기 묶음에 GLES 용 dEQP 는 없음 → 따로 빌드), glmark2 회귀 없음.
- 품: 3~5일. 의존: MV-01 의 1·2단계, MV-02.

**GL-02 · P1 · geometry 셰이더(GLES)** — MV-04 뒤
- 왜: GLES 3.2 적합성, AEP, 일부 Android 게임. 3.2 로 가는 길의 절반.
- 자리: `src/gallium/drivers/panfrost/pan_screen.c:565-573`, `pan_cmdstream.c`, `src/poly`. 되면 `OES/EXT_texture_cube_map_array` 는 저절로 켜짐(`st_extensions.c:1772-1775`).
- 할 일: PanVK 의 사슬을 gallium 으로 옮기거나, 그때 가서 "PanVK 위 Zink 로 GLES 3.2" 를 택할지 판단.
- 확인: 기기 없이 — shim 추적. 기기에서 — `dEQP-GLES31.functional.geometry_shading.*`.
- 품: GL-03 과 합쳐 40~65일(`gsts-plan.md` 7단계). 의존: MV-04.

**GL-03 · P1 · tessellation 셰이더(GLES) → GLES 3.2, AEP** — MV-08·GL-02 뒤
- 왜: 이것까지 되면 panfrost 가 블롭과 같은 GLES 3.2 를 냅니다(나머지 3.2 조건은 이미 충족 [증명: Mesa CI 의 G57 목록과 대조]).
- 확인: 기기 없이 — shim `es2_info` 의 버전 문자열. 기기에서 — `dEQP-GLES31.functional.tessellation.*`, `es2_info` 가 3.2.
- 자리: 판정 `src/mesa/main/version.c:530-552`, `st_extensions.c:1787-1802`.
- 할 일: 끝나면 3.2 와 `GL_ANDROID_extension_pack_es31a` 가 저절로. Waydroid 쪽 선언은 WD-04.
- 품: 위에 포함. 의존: MV-08, GL-02.

**GL-04 · P1 · ASTC decode mode 판정 비트 고치기 (upstream 에 보낼 수 있음)**
- 왜: Mesa 는 v7~v9 에서 `texture_features[0]` bit30 을 보는데, 자기 genxml(`v9.xml:143-144`)은 ASTC NARROW 를 형식 62·63(= `TEXTURE_FEATURES_1` bit30·31)으로 적습니다. 블롭 GLES 도 v9 에서 FEATURES_1 을 봅니다 [증명].
- 자리: `src/gallium/drivers/panfrost/pan_screen.c:919`(26.0.8 은 902), `src/panfrost/lib/pan_props.c:84-87`.
- 할 일: 세대 7~9 는 `texture_features[1]` 의 bit30·31, 10 이상은 `[0]` 의 bit30·31. PanVK 는 이 확장을 조건 없이 내므로(237줄) 기기 값에 비추어 그쪽도 맞는지 함께 확인.
- 확인: 기기 없이 — genxml 대조(shim 은 `~0` 을 돌려주므로 값 덮어쓰기 손잡이가 필요). 기기에서 — TL-02 로 읽은 `TEXTURE_FEATURES_0/1` 값과 확장 유무.
- 품: 4시간. 의존: 없음.

**GL-05 · P2 · v9 에서 `EGL_EXT_create_context_robustness`**
- 왜: Chromium·ANGLE 의 문맥 손실 복구, Qt. 블롭은 냄.
- 자리: `src/gallium/drivers/panfrost/pan_screen.c:742`(`dev->arch >= 10`), `pan_context.c` 의 `get_device_reset_status`.
- 할 일: 커널이 문맥별 잡 실패·리셋을 알려 주면(KP-03) 조건을 풂.
- 확인: 기기 없이 — shim `eglinfo` 에 이름. 기기에서 — 일부러 잡 시간 초과를 낸 뒤 `glGetGraphicsResetStatus`.
- 품: 5~10일. 의존: KP-03.

**GL-06 · P2 · `GL_EXT_shader_non_constant_global_initializers`**
- 왜: 엔진이 만든 ES 셰이더가 암묵적으로 기대하는 경우(Android 게임). Mesa 에 이름 자체가 없음.
- 자리: `src/compiler/glsl/ast_to_hir.cpp`, `src/mesa/main/extensions_table.h`.
- 할 일: GLSL 앞단에서 전역 초기값에 비상수를 허용하고 확장 등록.
- 확인: 기기 없이 — 드라이버와 무관하므로 빌더의 llvmpipe 로 셰이더 컴파일 시험까지 끝낼 수 있음. 기기에서 — 확장 목록.
- 품: 2~10일. 의존: 없음.

**GL-07 · P2 · 3D 블록 ASTC(`GL_OES_texture_compression_astc`) 연결**
- 왜: 블롭은 ASTC 3D 20종을 냄. 쓰는 앱은 거의 없음.
- 자리: 형식은 다 있음(`src/util/format/u_format.yaml:1323`, `src/mesa/main/formats.csv:372`, `src/panfrost/lib/pan_format.c:279-`, `extensions_table.h:502`). 빠진 것은 `src/mesa/state_tracker/st_extensions.c`·`st_format.c` 연결.
- 확인: 기기 없이 — shim `es2_info`. 기기에서 — `dEQP-GLES3.functional.texture.format.compressed.astc_*` 의 3D 판(이름은 확인 필요).
- 품: 2~10일. 의존: 없음.

**GL-08 · P2 · 배열 레이어 2048 → 4096**
- 왜: 블롭 4096. 큰 배열 텍스처를 쓰는 게임.
- 자리: `src/gallium/drivers/panfrost/pan_screen.c:779`(`max_texture_array_layers`).
- 할 일: 한 줄 + v9 텍스처 서술자의 레이어 칸 폭 확인.
- 확인: 기기 없이 — genxml 칸 폭, shim. 기기에서 — 레이어 4096 짜리 텍스처 만들기·표본 추출 dEQP.
- 품: 2~4시간. 의존: 없음.

**GL-09 · P2 · `GL_ARM_shader_framebuffer_fetch_depth_stencil`**
- 왜: Unreal 계열 모바일 렌더러(데칼·부드러운 입자). Mesa 코어에는 있고 llvmpipe 만 지원.
- 자리: `src/panfrost/compiler`(Valhall 쪽 타일 버퍼 깊이·스텐실 읽기), `src/gallium/drivers/panfrost/pan_screen.c`(cap).
- 확인: 기기 없이 — 컴파일러 단위 시험·역어셈블. 기기에서 — 확장 목록과 깊이 읽기 시험 장면.
- 품: 5~10일. 의존: 없음.

**GL-10 · P2(조건부) · 보호 콘텐츠 확장(`EGL_EXT_protected_content`, `EGL_EXT_protected_surface`, `GL_EXT_protected_textures`)**
- 왜: GPU 로 보호 화면을 합성해야 할 때만. 평면 경로에는 필요 없음.
- 자리: `src/gallium/drivers/panfrost/pan_screen.c`(`device_protected_context/surface`), `src/egl/drivers/dri2/egl_dri2.c:756-757`, `st_extensions.c:1872-1873`.
- 할 일: 보호 문맥·보호 자원 표시, 보호 대상에만 그리기, `glReadPixels`·보통 대상으로의 복사 거절, 보호 작업의 모든 메모리를 보호 heap 에서.
- 확인: 기기 없이 — 컴파일, 거절 경로 단위 시험. 기기에서 — 결과를 평면으로만 확인.
- 품: KP-04 에 포함해 어림. 의존: KP-04.

**GL-11 · P2 · OpenCL 조사**
- 왜: 블롭은 OpenCL 3.0 을 냅니다(3.0 전용 진입점 3개를 내보냄 [증명], 버전 문자열은 실행 때 조립). 우리 K 이미지에는 없음.
- 자리: Mesa `src/gallium/frontends/rusticl`, 루트 파일시스템 꾸러미 목록.
- 할 일: panfrost v9 위 rusticl 이 쓸 만한지(켜는 조건, 통과율) 조사만.
- 확인: 기기 없이 — shim 에서 장치가 보이는지. 기기에서 — `clinfo`.
- 품: 4시간. 의존: 없음.

하지 않는 것(쓰는 곳이 거의 없음): `GL_OVR_multiview` 계열, `GL_EXT_YUV_target`, `astc_decode_mode_rgb9e5`, `GL_EXT_external_buffer`, `EXT_EGL_image_array`, ARM 전용 이름들, `EGL_EXT_yuv_surface`·`EGL_ANDROID_image_crop`·`EGL_ARM_*`. `GL_ARM_mali_*_binary` 와 ES2 이상 문맥의 paletted texture 는 맞출 대상이 아닙니다.

### (c) 커널 panfrost — KP

**KP-01 · P0 · uAPI 1.3→1.6 되가져오기 가지를 전체 빌드해 K 이미지에 넣기** [이미 있음]
- 왜: timer query·shader clock(1.3), 문맥 우선순위 HIGH·LOW(1.5), HOST_CACHED 메모리와 SYNC_BO(1.6). Mesa 는 매개변수 유무가 아니라 드라이버 판을 봅니다(`panfrost_kmod.c:293`).
- 자리: 빌더 `~/src/wt/kernel-panfrost-uapi`, 가지 `android16-6.12-t70pro-panfrost-uapi`, 끝 `2546025c8`(17커밋, `panfrost_drv.c:822-823` 이 1.6 임을 오늘 확인). 내용은 `k-vulkan.md` 4-3.
- 할 일: 전체 Kleaf 빌드(지금까지는 커밋별 모듈 빌드만), DVFS 가지(`~/src/wt/kernel-panfrost-dvfs`)와 합칠 순서 정하기, 푸시, K 이미지에 넣기. MV-06 을 같은 이미지에 못 넣으면 그 사실을 기록에 남김(v9 는 아직 "broken driver" 깃발 뒤).
- 확인: 기기 없이 — 전체 빌드, 모듈 vermagic. 기기에서 — TL-02 도구가 드라이버 판 1.6 과 타임스탬프 주파수를 내는지, `es2_info` 에 `GL_EXT_disjoint_timer_query`·`GL_EXT_shader_clock`, `vulkaninfo` 메모리 종류에 HOST_CACHED.
- 품: 4시간 + 빌드 시간. 의존: 없음.

**KP-02 · P1 · 합성기가 높은 우선순위 문맥을 쓰게 하기** [추론: 노트에는 "합성기가 앱보다 먼저 그리게 하는 데 쓰여 체감 성능과 관련"까지만 있음]
- 왜: 앱이 GPU 를 꽉 채워도 Lomiri 화면이 밀리지 않게. 블롭에는 realtime 단계까지 있음.
- 자리: qtmir 의 EGL 문맥 생성부(위치는 이번에 확인하지 않음), Mesa 는 `src/panfrost/lib/kmod/panfrost_kmod.c:307-320` 이 이미 대응.
- 할 일: KP-01 뒤 `EGL_IMG_context_priority` HIGH 요청.
- 확인: 기기 없이 — 요청이 거절돼도 문맥이 만들어지는지. 기기에서 — 부하(glmark2) 중 화면 넘김 시간 비교.
- 품: 4~8시간. 의존: KP-01.

**KP-03 · P2 · 문맥별 리셋·잡 실패 상태 질의**
- 왜: GL-05(견고성 문맥).
- 자리: `drivers/gpu/drm/panfrost/panfrost_job.c`, `panfrost_drv.c`, `include/uapi/drm/panfrost_drm.h`.
- 할 일: upstream 에 같은 것이 있는지 먼저 확인(1.5 의 JM 문맥). 없으면 문맥별 실패 횟수를 돌려주는 질의를 더함.
- 확인: 기기 없이 — 모듈 빌드. 기기에서 — 일부러 낸 잡 시간 초과 뒤 값 증가.
- 품: 3~5일. 의존: KP-01.

**KP-04 · P2(조건부, 큼) · panfrost 보호 모드**
- 왜: 보호 영상을 GPU 로 합성해야 할 때만(영상에 효과·변형, 보호 영상 둘 이상, Android 식 보호 합성). 평면 경로(1.3절)에는 필요 없음.
- 자리: `drivers/gpu/drm/panfrost/panfrost_regs.h:48-55`(GPU 명령이 0x01~0x08 뿐), 잡 스케줄러, GEM 가져오기, `include/uapi/drm/panfrost_drm.h`.
- 할 일(kbase 가 하는 방식 [증명]): 들어가기 = `GPU_COMMAND` 에 0x09(TEE 호출 없음), 나오기 = GPU 소프트 리셋, 상태는 `GPU_STATUS` 비트 7. 두 슬롯을 비운 뒤에만 전환, 보호 작업 묶음이 끝나면 리셋 뒤 주소 공간·인터럽트 복구. 보호 BO 는 CPU 매핑·vmap·devcoredump·성능 카운터에서 제외. 보호 작업이 쓰는 메모리(타일러 힙·정점 출력·렌더 대상)는 모두 보호 heap 에서 고정 크기로(쪽 오류로 자라는 힙 불가).
- 확인: 기기 없이 — 컴파일, 스케줄러 단위 시험. 기기에서 — 보호 대상에 그린 결과를 평면으로 내어 눈으로. "보통 모드 GPU 가 보호 메모리를 읽으면 어떻게 되는지" 실험은 하지 않습니다.
- 품: 2~4달, 될지 불확실(보호 모드에서 SVP 영역 접근이 허용되는지는 [추론]).
- 의존: 소유자 결정.

### (d) mediatek DRM — 일반 KMS 의 보안 평면 — KD

**KD-01 · P0 · 가지 `t70pro-kms-secure` 를 `t70pro` 와 합쳐 전체 빌드·푸시** [이미 있음]
- 왜: 1.3절의 6~9번이 이 가지에 달려 있습니다. Mir 는 사설 ioctl 없이 표준 `drmPrimeFDToHandle` 만 씁니다.
- 자리: 빌더 `~/src/wt/kdm-kms-secure`, 끝 `29ce53f`(오늘 확인. `b99fd38` 은 아직 안 들어 있음, 원격에 없음). 들어 있는 것: `5548bfb`+`4300e23`+`e6ec722`(보안 PRIME 가져오기), `323271c`(zpos), `4f1b2bc`(두 평면 대역폭), `82f1b71`(CPU 접근 차단), `9b8ff16`(모든 평면으로 보안 모드 판정 + 화면 끄기), `a6467d4`(`COLOR_ENCODING`/`COLOR_RANGE`, 못 읽는 형식 거절), `760ac4f`, `bda3453`(debugfs `state`), `e2f8d29`, `dbd81d1`+`091076f`(사설 ioctl 정리), `e9288ae`, `5e1e54f`+`a2638d1`, `29ce53f`(modifier 보안 비트 무시).
- 할 일: `b99fd38` 과 합침(`a2638d1` 때는 충돌 없이 합쳐져 컴파일 확인됨. `29ce53f` 로 다시), `mediatek_drm_v1.ko`(1단계 목록 81행)와 `mtk_disp_sec.ko`(2단계 목록 162행)를 **같은 Kleaf 빌드에서** 만들어 둘 다 교체(새 이벤트 번호와 `sec_dma_buf` 칸을 같이 씀). 지금까지는 오브젝트 컴파일만 했고 링크·modpost 는 처음입니다. Gitea 에 푸시하기 전에는 작업 트리를 지우지 않음.
- 확인: 기기 없이 — 전체 빌드, `k-video-l1-impl/kernel-tools/unit-checks.sh`. 기기에서 — `kernel-overlay-followups.md` 10절 1~15번(단 6번의 mmap·`MAP_DUMB`·GETFB2 시도는 뺌, 4절 참고), H 구성에서 `generic-kms=0` 이고 기존 L1 결과가 그대로인지.
- 품: 4~8시간 + 빌드. 의존: KD-02.

**KD-02 · P0 · 뒤늦게 들어온 3커밋(`e6ec722`, `091076f`, `29ce53f`)과 가지 전체의 두 번째 검수**
- 왜: 2차 검증은 `a2638d1` 까지, 그것도 커밋 설명과 일부 차이만 읽었습니다. `e6ec722` 는 "이 기기에서 보안 PRIME 가져오기가 한 번도 안 돌았다"를 고친 핵심 커밋입니다.
- 볼 것: H 구성(배치 정보를 본 뒤)에서 동작이 그대로인지, 오류 경로의 참조 수, `mtk_drm_crtc` 의 `gce_obj` 앞·`mtk_drm_private` 의 `unreference` 앞에 칸이 끼어들지 않았는지(KD-03).
- 확인: 기기 없이 — 커밋별 컴파일(`k-video-l1-impl/kernel-tools/cc.sh`), 검수 기록을 `kernel-overlay-followups.md` 에 덧붙임. 기기에서 — KD-01 과 같음.
- 품: 3~4시간. 의존: 없음.

**KD-03 · P1 · `mtk_disp_sec.ko` 와 `mediatek_drm_v1.ko` 의 구조체 어긋남을 컴파일 때 지키기**
- 왜: 순정부터 두 모듈이 다른 머리 파일로 빌드됩니다(`gce_obj.base` 2408 대 2512, `mtk_drm_private.data` 16616 대 16744). 지금은 해가 없지만 v1 쪽 앞부분에 칸을 넣으면 보안 GCE 클라이언트 자리(2304)가 어긋납니다. H 의 L1 도 같은 코드를 탑니다.
- 자리: `drivers/gpu/drm/mediatek/mediatek_v2/v1/mtk_drm_crtc.h`, `mtk_drm_drv.h`. 뽑는 도구 `k-video-l1-impl/kernel-tools/layout-probe.c`.
- 할 일: 같아야 하는 오프셋(2248, 2304 등)에 `BUILD_BUG_ON` 과 설명 주석. 어긋남 자체는 기기 확인 없이 고치지 않음.
- 확인: 기기 없이 — 두 머리 파일 묶음으로 `layout-probe.c` 를 각각 컴파일해 표와 같은 값이 나오는지, 일부러 칸을 넣으면 빌드가 깨지는지. 기기에서 — 없음.
- 품: 2~3시간. 의존: KD-01.

**KD-04 · P2 · 사설 ioctl `MTK_SET_OVL_LAYER`·`MTK_MAP_DMA_BUF`·`MTK_SET_DDP_MODE` 를 일반 KMS 구성에서 마스터 전용으로**
- 왜: 인증만 된 클라이언트가 화면 층·경로를 직접 건드릴 수 있음. 보호 내용을 읽는 길은 아니지만 화면을 망가뜨릴 수 있음.
- 자리: `drivers/gpu/drm/mediatek/mediatek_v2/v1/mtk_drm_drv.c` 의 ioctl 표(`b99fd38` 기준 11174줄 부근).
- 할 일: 배치 정보를 본 적이 없을 때만 `DRM_MASTER` 요구(H 는 그대로).
- 확인: 기기 없이 — 컴파일. 기기에서 — H 구성 회귀(HWC 가 이 ioctl 을 쓰는지 기록으로).
- 품: 2~4시간 + 검수. 의존: KD-01.

**KD-05 · P2 · ESD 복구·DSI 모드 전환 뒤 보안 층 되살리기**
- 왜: 지금은 다음 영상 프레임까지 그 자리가 검정(멈춘 영상이면 계속 검정).
- 자리: `mtk_drm_crtc.c` 의 층 되살리기(`e9288ae` 가 보안 층을 보통 GCE 로 쓰지 않게만 해 둠).
- 할 일: 먼저 이 패널에 ESD 검사가 도는지 기기에서 확인(`dmesg | grep -i esd`). 돈다면 커널이 보안 스레드로 되살리거나, 합성기가 영상 평면의 `FB_ID` 를 화면 커밋마다 같이 실음.
- 확인: 기기에서만.
- 품: 기기 확인 뒤 어림. 의존: KD-01, 부팅 A·B.

**KD-06 · P2 · 일반 클라이언트에 OVL0(4층) 열기**
- 왜: 보호 영상 둘 이상, 커서 평면. 지금은 OVL0_2L 두 층뿐(`4e0d04c` 가 일부러 미룸).
- 자리: `mtk_drm_drv.c:1961-1985`(평면 2 이상 거절), 평면→하드웨어 층 대응.
- 확인: 기기 없이 — 컴파일. 기기에서 — `modetest` 로 층 3·4 와 대역폭.
- 품: 큼(10일 이상, 어림 근거 약함). 의존: KD-01.

### (e) Mir / qtmir / Lomiri — 덧평면과 구멍 — MQ

**MQ-01 · P0 · Mir(`t70pro-kms-l1`)와 qtmir(`t70pro-kms-video`)를 올리고 같은 실행에서 함께 빌드** [이미 있음]
- 왜: 두 쪽을 함께 빌드하거나 돌려 본 적이 없습니다. qtmir 는 4012 머리 파일을 보고 빌드되고, 그렇게 빌드된 qtmir 는 4012 가 든 Mir 에서만 돕니다(`can_place()`).
- 자리: 빌더 `~/src/wt/mir2-kms-l1`(끝 `5f90ea35b6bf155b7365740504234130f5262c74`, 패치 4006·4007·4008·4011·4012·4013, 꾸러미 `+t70pro9`), `~/src/wt/qtmir-kms-video`(끝 `68ea22fcf38cddbe302db14610d635e24b13e116`, t70pro10). 둘 다 `t70pro` 로 빨리 감기 가능, 푸시 전.
- 할 일: 포크에 푸시(공개 저장소이므로 소유자 절차대로) → 포트 `host/build-debs.sh` 의 `mir_packaging_rev`·`qtmir_rev` 고정 → 깨끗한 chroot 에서 Mir 먼저, 그 dev 꾸러미로 qtmir. 이미지에는 같은 실행에서 나온 것만.
- 확인: 기기 없이 — 꾸러미 빌드 + 양쪽 단위 시험, MQ-03. 기기에서 — `mir-kms-passthrough.md` 10절 1~12번, `qtmir-kms-video.md` 6절 1~6번.
- 품: 1일(빌드 시간 포함). 의존: 없음(기기 동작은 KD-01, VD-01).

**MQ-02 · P0 · 포트의 K 세션 환경 값**
- 자리: 포트 저장소 `overlay/system/usr/share/t70pro/gfx-mode-kms*.env`(가지 `kms-modules`·`kms-video` 와 한 줄씩 겹칠 수 있음).
- 할 일: `MIR_SERVER_PLATFORM_DISPLAY_LIBS=mir:atomic-kms`(지금 `mir:gbm-kms`. gbm-kms 는 원자적 커밋이 없어 보호 영상이 검정으로만 나옴), `MIR_CLIENT_BUFFER_PASSTHROUGH=1`, `MIR_PROTECTED_BUFFER_CONVERTER=/usr/lib/aarch64-linux-gnu/secure-video-blit/secure-video-blit-mir.so`, 커서 null(atomic-kms 의 커서는 옛 ioctl 이라 영상 중 따로 커밋을 냄). 렌더링 쪽은 gbm-kms 모듈이어야 함(4008 이 거기 있음). H 환경에는 넣지 않음.
- 확인: 기기 없이 — 가짜 `gfx-mode` 로 H/K 출력 비교, `k-vmtest` 의 QEMU 에서 atomic-kms 로 Lomiri 가 뜨는지. 기기에서 — Mir 기록의 `client buffers can be shown on plane …` 한 줄과 `Selected rendering driver`.
- 품: 2~3시간. 의존: MQ-01.

**MQ-03 · P1 · 보호 dma-buf 경로의 빠진 시험 채우기**
- 왜: `ProtectedDmabufBuffer` 경로에 단위 시험이 없고, 4011 은 들이기만 했습니다.
- 할 일: (1) 단위 시험 추가 (2) VM 에서 `MIR_PROTECTED_DMABUF_EXPORTERS=udmabuf`(또는 `system`)로 보통 버퍼를 보호 취급시켜 "EGL 가져오기를 안 한다"를 확인 (3) 통과를 켠 채(출력 표면 ARGB) 평소 화면 회귀. vkms 로 두 평면 커밋까지 돌릴 수 있는지는 확인 필요 [추론: 평면 1 에 Pre-multiplied 속성이 없으면 싱크가 안 나옴].
- 자리: 빌더 `~/src/wt/mir2-kms-l1` 의 단위 시험(패치 4006·4007·4013 쪽), `k-vmtest` 의 QEMU 틀.
- 확인: 이 티켓이 곧 "기기 없이" 확인입니다. 기기에서는 `mir-kms-passthrough.md` 10절 3~5번이 같은 것을 봅니다.
- 품: 4~8시간. 의존: MQ-01.

**MQ-04 · P1 · 거절 뒤 다시 시도 규칙 맞추기**
- 왜: 커널 노트는 "`-EBUSY` 는 다음 프레임에 다시, `-EINVAL` 은 영상 없이", Mir 는 까닭을 가리지 않고 60프레임 뒤에 다시. `b99fd38` 의 "이벤트가 밀리면 논블로킹 커밋이 `-EBUSY`" 와 만나면 영상이 1초씩 사라질 수 있음 [추론].
- 자리: mir2-packaging `debian/patches/4013…`(atomic-kms 싱크의 실패 기억).
- 할 일: errno 로 갈라 `-EBUSY` 는 다음 프레임, 나머지는 지금처럼.
- 확인: 기기 없이 — 단위 시험(가짜 DRM 이 `-EBUSY` 를 한 번 냄). 기기에서 — 재생 중 화면 캡처 출력을 켰다 끔.
- 품: 2~4시간. 의존: MQ-01.

**MQ-05 · P2 · 뒤로 미룬 것(기기에서 재 본 뒤 결정)**
- 프레임버퍼 캐시(지금은 프레임마다 PRIME 가져오기 + AddFB2 + RmFB), `convert()` 를 화면 스레드 밖으로(1~2ms 를 넘으면), 보호 영상이 둘이면 하나는 보여 주기, 변환기 인터페이스에 원본 색 정보(ABI 3 — 지금은 "720줄 이상 BT.709" 로 짐작).
- 자리: 패치 4013, `<mir/graphics/protected_buffer_converter.h>`, secure-video-blit `mir/svb_mir_converter.c`(두 머리 파일을 같이 고칠 것).
- 확인: 기기에서 — 부팅 B 의 커밋 왕복 시간과 `svb-tool pattern --check --count 60`.
- 품: 각 0.5~2일. 의존: 부팅 B.

### (f) Waydroid — 보호 버퍼 — WD

**WD-01 · P0 · K 판 hwcomposer: 보호 층을 linux-dmabuf 로**
- 왜: L1 소비자는 Waydroid(넷플릭스 등)입니다. H 패치는 `android_wlegl` 로 넘기므로 K 에서는 못 씁니다.
- 자리: waydroid 포장의 `hardware-waydroid-hwcomposer-protected-overlay.patch`(H 용)와 hwcomposer 의 `gralloc_handler.cpp:191`(평면 0 만 보냄).
- 할 일: 보호 층을 SurfaceFlinger GPU 합성에서 빼고 자기 subsurface(프레임 아래)에. 버퍼는 핸들의 fd 하나를 linux-dmabuf `wl_buffer` 로, 보이는 부분은 `wp_viewport` 원본 사각형으로. CPU 로 읽거나 GPU 로 가져오지 않음. 보호 표시는 따로 보내지 않음(Mir 가 heap 이름으로 앎). `persist.waydroid.widevine_l1=true` 는 그대로.
- 확인: 기기 없이 — 빌드, Lomiri VM 에서 보통 버퍼를 보호 취급시켜 subsurface 배치만 확인. 기기에서 — K 구성 넷플릭스: `dumpsys media.drm` L1, 화면에 영상, 셸 캡처는 검정, kbase 가 아니므로 기록 10번은 해당 없음.
- 품: 2~4일. 의존: WD-02, MQ-01, KD-01, VD-01.

**WD-02 · P0 · K 판 이미지의 영상 버퍼는 MTK 할당기로 — 할당기·매퍼가 kbase·`ged` 없이 도는지**
- 왜: 호스트 C2 가 minigbm 핸들을 모릅니다. 할당기는 `libged`·`libgpud`·`libmtk_mali_user` 를 링크합니다. 안 되면 Waydroid 영상(일반·보호) 전체가 막힙니다.
- 자리: 진행 중인 작업 `<scratchpad>/kalloc/`, 포트 가지 `kms-modules` 의 `/usr/libexec/t70pro/gralloc-check`(내용은 이번에 읽지 않음 — 그 작업의 결과를 따름).
- 확인: 기기 없이 — 그 작업의 VM 시험. 기기에서 — K 부팅에서 `gralloc-check`, `waydroid-media-check`.
- 품: 그 작업의 어림을 따름. 의존: 없음.

**WD-03 · P1 · 일반 영상 층: 여러 평면과 모디파이어**
- 왜: K 에서 Waydroid 영상을 Lomiri 의 Mesa 가 가져오려면 NV12 의 평면 1 위치·피치와 `NV12_BLK` → `0x0b00000000000001` 이 필요. 지금은 평면 0 만 보냄.
- 자리: Waydroid hwcomposer `gralloc_handler.cpp:191`.
- 할 일: 매퍼의 표준 메타데이터에서 평면 배치·DRM 형식·모디파이어를 읽어 linux-dmabuf 로. 압축(`UFO`) 형식은 거절.
- 확인: 기기 없이 — 빌드. 기기에서 — MTK 매퍼가 그 값을 주는지 hwcomposer 기록으로, 영상 색·타일 깨짐.
- 품: 1~2일. 의존: WD-02, MQ-01(4011).

**WD-04 · P1 · K 판 이미지의 GLES 선언값 점검**
- 왜: 순정은 `ro.opengles.version=196610`(3.2)과 `android.hardware.opengles.aep` 를 선언합니다. panfrost 는 3.1 이라 그대로 물려받으면 앱이 없는 기능을 씁니다.
- 자리: Waydroid K 판 vendor 의 `build.prop`·기능 선언 xml.
- 할 일: 지금은 3.1(196609)·AEP 없음으로, GL-03 이 끝난 뒤 올림.
- 확인: 기기 없이 — 이미지 안 파일. 기기에서 — `waydroid shell getprop ro.opengles.version`, `pm list features`.
- 품: 1~2시간. 의존: 없음(올리는 것은 GL-03).

### (g) 영상 디코딩 경로 — VD

**VD-01 · P0 · 보안 MDP 변환 서비스(secure-video-blit) 저장소 만들기·Soong 빌드·핀** [이미 있음]
- 왜: OVL 이 블록 NV12 를 못 읽고 평면 확대·축소가 없으므로 MDP 변환이 꼭 한 번 필요합니다. 순정에서는 HWC 안의 `DpAsyncBlitStream2` 가 합니다.
- 자리: 빌더 `~/src/wt/secure-video-blit`(가지 `main`, 끝 `0ca84c695edadc768fbf55794fd97563d445f6e9`, 원격 없음).
- 할 일: 저장소 만들기(공개 여부는 소유자 결정, 4절의 위생 메모 참고) → halium-16 매니페스트 한 줄과 `device/teclast/t70pro/halium/halium.mk` 의 `PRODUCT_PACKAGES += securevideoblitd` → `m securevideoblitd`(Soong 은 처음) → 포트 `build-debs.sh` 핀과 깨끗한 chroot 빌드(이미지의 libgbinder 1.1.55) → K 기동 스크립트에 `setprop sys.securevideoblit.allow_uids …`, `setprop sys.securevideoblit.enable 1`.
- 확인: 기기 없이 — 시험 넷(`core` 144, `mdp-backend` 129, `client` 107, `mir-module` 52), Soong 빌드. 기기에서 — `secure-blit-service.md` 8절 1~8번. 처음 도는 부분: 벤더 라이브러리의 sphal 적재, 바인더로 fd 넘기기.
- 품: 1일. 의존: 없음.

**VD-02 · P0 · media-hub `dmabuf` 백엔드 포크 올리기 → 그다음 포트 `kms-video` 합치기** [이미 있음]
- 왜: K 에서 Qt5 앱의 하드웨어 디코딩(H 에서는 됨 → K 에서도 되어야 함). **순서가 중요**: 포크에 `dc73c56` 이 없는데 포트를 합치면 `build-debs.sh` 가 media-hub 에서 멈춥니다.
- 자리: 빌더 `~/src/wt/media-hub-kms`(가지 `t70pro-kms-video`, `dc73c56af3d117fc3900aa1fe4272a113cb915dc`), `~/src/wt/port-kms-video`(가지 `kms-video`, `a1b0770`). 포트에는 디코더 노드 ACL 규칙, K 전용 환경(`CORE_MEDIA_SERVICE_BACKEND=dmabuf`, V4L2 디코더 순위 300), 점검 스크립트가 들어 있음.
- 확인: 기기 없이 — 빌더 시험(통과 기록 있음), 빌드. 기기에서 — `media-hub-v4l2.md` 9절 1~10번.
- 품: 2~3시간. 의존: 없음.

**VD-03 · P1 · K 구성의 컨테이너가 남겨야 하는 모듈·서비스 점검**
- 왜: 디코딩·TEE·MDP 는 GPU 와 무관한데, K 구성이 GPU 모듈을 뺄 때 같이 빠지면 L1 과 하드웨어 디코딩이 통째로 안 됩니다.
- 자리: 포트 가지 `kms-modules`, `modules/vendor_dlkm.modules.load`(82-93, 140, 162행).
- 남길 것: `gz_*`, `trusted_mem`, `mtk_sec_heap`, `iommu_gz`, `cmdq-sec-drv`, `mtk_disp_sec`, `widevine_driver`, `mdp_drv_mt6789`, `mtk-vcu`·`mtk-vcodec-*`·`vdec-fmt`, 서비스 `teed`, `v3avpud-64b`, C2, Widevine HAL, 할당기, 그리고 첫 확인 전까지 화질 서비스(`vendor.mediatek.hardware.pq_aidl-service`). `mali_prot_alloc_mt6789_a16w_jm.ko` 는 빼도 됨(이 기기에서 하는 일이 없음 [증명]).
- 확인: 기기 없이 — K 용 모듈 목록과 rc 를 아래 목록과 대조. 기기에서 — 부팅 B 의 `lsmod`, `/dev/mtk_mdp`·`/dev/mdp_sync`·`/dev/vcu` 유무, `svb-tool caps`.
- 품: 2~3시간. 의존: 없음.

**VD-04 · P1 · `CONFIG_UDMABUF` 확인**
- 왜: 없으면 K 에서 소프트웨어 디코딩 영상(하드웨어가 못 푸는 코덱)이 media-hub `dmabuf` 백엔드로 안 나옵니다.
- 자리: `kernel-6.12` 의 `t70pro-halium.config`(Image 옵션은 여기. 모듈 쪽 `t70pro.config` 는 Image 에 안 들어감).
- 확인: 기기 없이 — 빌드한 Image 에 `extract-ikconfig`. 기기에서 — `kms-video-check` 의 `nodes.txt` 에 `/dev/udmabuf`.
- 품: 1시간(+커널 빌드). 의존: 없음.

**VD-05 · P1 · 10비트 타일(`MT2T`) 영상 가져오기**
- 왜: H 구성에서는 10비트(HEVC Main10 등)가 재생됩니다. K 에서는 Mesa 26.0.8 이 8비트 NV12 타일만 가져오므로 소리만 나옵니다 → 순정 수준에 필요.
- 자리: Mesa `src/gallium/drivers/panfrost/pan_resource.c:130-170`(MTK 타일 가져오기), `pan_mod_conv_cso.h:91-108`(타일 풀기 셰이더), `pan_screen.c:448-461`.
- 할 일: 먼저 디코더가 10비트에서 무엇을 내는지 기기에서 확인(부팅 A 의 `kms-video-check`). `MT2T` 면 가져오기·풀기에 형식을 더하거나, 그 스트림만 소프트웨어 디코더로 돌림.
- 확인: 기기 없이 — 타일 풀기 셰이더를 llvmpipe 로 돌리는 단위 시험(가능한지 확인 필요). 기기에서 — 10비트 시험 영상 재생.
- 품: 5~10일(어림 근거 약함). 의존: VD-02, 부팅 A.

**VD-06 · P2 · 뒤로 미룬 것**
- qtvideo-node 5줄 수정(`src/shadervideoshader.cpp`, 기기에서 한 앱의 영상 둘이 섞일 때만 — H 의 그리기 경로도 바뀜), 브라우저 V4L2·Qt6 GStreamer 백엔드(H 에서도 없는 기능).
- 확인: 기기에서 — 부팅 B 의 디코딩 단계 결과를 보고 결정.
- 품: 5줄 수정 2시간, 나머지는 어림 없음. 의존: VD-02.

### (h) 도구 — TL

**TL-01 · P0 · kbase 잡 기록기: 회차를 버리게 만드는 결함 고치고 합치기** [이미 있음]
- 왜: 블롭의 실제 잡 사슬(GS·TS·XFB·간접·보호)을 보는 유일한 길. 0번 회차가 "첫 실행 시험"인데 지금 스크립트는 기록이 0.3초 안에 끝나면 실패로 잘못 알리고 `status.txt`·`dmesg.txt` 없이 끝납니다 [재현됨].
- 자리: 빌더 `~/src/wt/kmod-kbase-capture`(가지 `t70pro-kbase-capture`, `0b64833`·`3477783`·`1198b3d`, 푸시 전). 경로 `gpu/gpu_mali/mali_avalon/a16w_jm/tools/jm_capture/`, 드라이버 `…/drivers/gpu/arm/midgard/mali_kbase_jm_capture.c`.
- 할 일: (1) `kbjm-capture.sh` — `kill -0` 판정 대신 `capture.kbjm` 크기나 `wait` 종료 값으로, 어느 길로 끝나든 status·dmesg 를 남김 (2) `kbjm_decode.c` 의 `decode_child()` 에 `setvbuf(out, NULL, _IOLBF, 0)` 한 줄(pandecode 가 assert 로 죽어도 거기까지의 출력이 남음) (3) 정리 순서: `debugfs_remove` 를 참조 놓기 앞에 (4) `test/compile-check.sh` 의 make 줄에 `KCFLAGS=-D__ANDROID_COMMON_KERNEL__` (5) `t70pro` 에 합쳐 Kleaf 빌드(`CONFIG_MALI_MTK_JM_CAPTURE=y`), 푸시.
- 확인: 기기 없이 — `compile-check.sh`, `run-shim-test.sh`(gles-smoke 원자 34·잡 43, pvk-smoke 원자 54·잡 88 이 글자까지 같을 것), 곧바로 끝나는 가짜 스트림으로 스크립트. 기기에서 — 0번 회차(`selftest`).
- 품: 4~8시간. 의존: 없음.

**TL-02 · P0 · panfrost 매개변수 덤프 도구를 기기 묶음에 넣기**
- 왜: 기기에서만 답할 수 있는 질문 여러 개가 레지스터 값 몇 개에 달려 있습니다: `TEXTURE_FEATURES_0..3`(BC 유무, ASTC decode mode), `THREAD_MAX_WORKGROUP_SIZE`·`THREAD_MAX_BARRIER_SIZE`, 코히어런시, shader present, 드라이버 판, 타임스탬프 주파수.
- 자리: 빌더 `~/src/wt/mesa-feat/device-bundle`(→ `~/out/panvk-device-tests`). Mesa 의 `src/panfrost/tools/panfrost_texfeatures`(빌드 `build/base/src/panfrost/tools/` 에 있음)를 넣고, `DRM_IOCTL_PANFROST_GET_PARAM` 을 번호대로 찍는 30줄짜리 프로그램을 더함.
- 확인: 기기 없이 — shim 에서 실행. 기기에서 — K 부팅 한 번.
- 품: 1~2시간. 의존: 없음.

**TL-03 · P0 · 회차 스크립트 두 개(H 용, K 용)를 포트 저장소에**
- 왜: 실기 한 번이 비쌉니다. 모든 단계가 파일을 남기고 단계마다 `sync` 해야 하며, 손으로 긴 명령을 치지 않게 해야 합니다.
- 자리: 포트 저장소 `tests/`(이름에 장비명 넣지 않음). 내용은 3절.
- 확인: 기기 없이 — 가짜 debugfs·가짜 도구로 끝까지 돌려 단계마다 파일과 `PROGRESS` 가 남는지, 중간에 죽여도 그때까지의 기록이 남는지. 기기에서 — 부팅 A·B 그 자체.
- 품: 4시간. 의존: TL-01, TL-02.

**TL-04 · P1 · 기록기에 완료 시점의 두 번째 훅**
- 왜: 제출 시점 기록으로는 GPU 가 고쳐 쓴 잡(간접 그리기·파일럿)이 "고치기 전 틀"로만 보입니다. 타일러 힙 Top/Bottom 변화, 질의 결과도 완료 뒤에야 보임.
- 자리: `…/midgard/mali_kbase_jd.c` 의 `kbase_jd_done_worker`, `mali_kbase_jm_capture.c`.
- 할 일: 원자가 끝난 뒤 바뀐 쪽만 한 번 더 기록. 보호·가져온 영역을 읽지 않는 검사는 같은 함수를 그대로 탐.
- 확인: 기기 없이 — `compile-check.sh`, shim 시험에 완료 레코드 추가. 기기에서 — `indirect` 기록에서 고쳐진 Malloc vertex 잡이 보이는지.
- 품: 1일. 의존: TL-01.

**TL-05 · P1 · 디코더에 블롭 규칙 넣기**
- 왜: 블롭 사슬을 사람이 읽을 수 있게.
- 자리: `tools/jm_capture/kbjm_decode.c`.
- 할 일 [모두 증명된 사실]: 원자 72바이트(`frame_nr`@0x40, 값 0), 소프트 잡 `core_req` 표(0x202/0x203/0x209/0x20a/0x221/0x205~0x207, 0x20·0x100 규칙), `SOFT_JIT_ALLOC` 의 `jc` = `base_jit_alloc_info` 배열·`nr_extres` = 개수, 잡 앞 16바이트 꼬리표(원래 종류), 잡 종류 10(0x180 바이트)·11(0x200 간격)·4(0x100 간격)와 Null 로 바뀐 잡. kbase ioctl 은 28종(27 아님).
- 확인: 기기 없이 — shim 은 소프트 잡·외부 자원·64바이트 배치를 내지 않으므로 손으로 만든 기록 파일로 그 갈래를 시험. 기기에서 — 부팅 A 의 기록.
- 품: 1~2일. 의존: TL-01.

**TL-06 · P1 · 노트 바로잡기**
- 왜: 틀린 문장이 다음 작업의 근거로 쓰이지 않게.
- 자리·할 일: `gsts-plan.md` 126–128줄(`fillModeNonSolid=1`·`shaderClipDistance=1` 은 감싸개 ICD 값이고 블롭 값은 `vulkan-caps.md` 5절; Zink 가 블롭 위에서 GL 2.1 이상을 낸 것도 감싸개 덕분), `job-construction.md` 의 덤프 안내(`disasm/helpers-full/` 와 `TABLE.txt` 만 볼 것), ioctl 27 → 28, Mesa 참조 트리 경로(`~/src/wt/mesa-panvk` 는 없어짐 → `~/src/wt/mesa-panvk-vm`).
- 확인: 읽어 보기.
- 품: 30분. 의존: 없음.

**TL-07 · P1 · v9.xml 에 Indexed vertex(종류 10) 잡 배치 초안 — pandecode 해석용**
- 왜: 블롭은 v9 에서 종류 10 을 실제로 씁니다 [증명]. pandecode 가 모르면 그 사슬에서 멈춥니다.
- 자리: `src/panfrost/genxml/v9.xml`, `src/panfrost/genxml/decode_jm.c`.
- 할 일: 384바이트 — +0x34 정점 수(4의 배수), +0x38 타일러, +0x68 Scissor, +0x70 점 크기, +0x78 인덱스, +0x80 Draw(+0x88 Vertex array 포인터는 소프트웨어가 씀), +0x100·+0x140 셰이더 환경. 드라이버에서는 쓸 곳이 생길 때까지 쓰지 않음. Tiler Context 크기는 늘리지 않음(1.5절).
- 확인: 기기 없이 — genxml 빌드, 손으로 만든 잡으로 pandecode. 기기에서 — `gears`·`pvk-tri` 기록이 끝까지 풀리는지.
- 품: 2~3일. 의존: TL-01(먼저 고쳐야 "어디서 멈췄는지"가 남음).

**TL-08 · P2 · PanVK v9 형식 표 전체를 shim 에서 뽑아 블롭 표와 줄 단위 대조**
- 왜: 이번에는 소스로만 비교했습니다. 형식 298개 가운데 어긋나는 것(USCALED 정점 형식, 24비트 RGB, R64, YCbCr 10비트, D32S8 linear 등)을 모릅니다.
- 자리: 빌더 `~/src/wt/mesa-feat/build/base` + `shim-env.sh`. 결과는 `blob/notes/vulkan-caps-raw.txt` 에 덧붙임(6절과 같은 꼴).
- 확인: 기기 없이 끝남. 기기에서 — 부팅 A 의 `blob-vkjson.json`, 부팅 B 의 `vulkaninfo-panvk.txt` 와 다시 대조.
- 품: 4시간. 의존: 없음.

**TL-09 · P2 · 출시용 빌드에서 `CONFIG_MALI_MTK_JM_CAPTURE` 빼기**
- 왜: 루트 전용 debugfs 지만 다른 앱의 GPU 메모리를 읽는 기능입니다(이미 있는 `mem_view` 보다 범위는 좁음).
- 자리: `vendor/mediatek/kernel_modules` 의 `config/fragment/mt6789.fragment`.
- 확인: 기기 없이 — 끈 빌드에서 capture 심볼 0개(`llvm-nm`). 기기에서 — `/sys/kernel/debug/mali0/jm_capture` 없음.
- 품: 30분. 의존: 기록 회차가 끝난 뒤.

---

## 3. 기기 회차 — 이미지 한 번 설치, 부팅 두 번(H, K)

원칙(사용자 기억 기록): 시험 한 번이 비쌈 · 모든 단계가 남는 기록을 씀 · 설치는 리커버리 `adb sideload` 의 update.zip · 슬롯 전환·재부팅은 사용자가 · 긴 명령은 스크립트 파일로 · 기기로 보내고 받기 전에 크기를 말하고 허락받기 · 소리가 나는 시험은 먼저 말하고 음량을 낮춤 · 사용자가 쓰는 화면을 건드리지 않음.

아래 명령은 **이 작업에서 돌려 본 것이 아닙니다**(기기 접근 없음). 노트와 스크립트 소스에서 옮겼고, `<…>` 는 그때 채울 값입니다. TL-03 이 이것을 스크립트 두 개로 만듭니다.

### 3.0 회차 전에 이미지에 들어가야 하는 것

| 넣을 것 | 티켓 | 없으면 |
|---|---|---|
| `mediatek_drm_v1.ko` + `mtk_disp_sec.ko`(같은 빌드) | KD-01 | K 의 보안 평면 단계 전부 못 함 |
| kbase 모듈(기록기 포함) + 고친 `kbjm-capture.sh` | TL-01 | H 의 기록 단계 전부 못 함 |
| panfrost 1.6 모듈 | KP-01 | 타이머·메모리 종류 확인 못 함 |
| Mir `+t70pro9`(kms-l1), qtmir t70pro10, K 환경 | MQ-01, MQ-02 | Lomiri 안의 영상 단계 못 함 |
| `securevideoblitd`(system_ext) + `libsecure-video-blit0`, `secure-video-blit-mir`, `secure-video-blit-tools` | VD-01 | 보안 시험 무늬 못 함 |
| media-hub `+t70pro1`, 포트 `kms-video`(`gstreamer1.0-tools`, `v4l-utils`, `gstreamer1.0-gl`) | VD-02 | 디코딩 단계 못 함 |
| `/userdata/panvk-device-tests`(117MB, 전송 전 허락) + TL-02 도구 | TL-02 | PanVK·레지스터 단계 못 함 |
| 짧은 시험 영상 파일(H.264, VP9) | — | 디코딩 단계 못 함 |

Waydroid K 판(WD-01·WD-02)이 이때까지 안 되면 "K 구성의 넷플릭스 L1" 만 다음 회차로 넘깁니다. 나머지는 이 한 번에 됩니다.

### 3.1 부팅 A — H 구성(평소 부팅, kbase 블롭). 읽기와 기록만

```sh
#!/bin/sh
# 루트로 실행. 결과: /var/log/t70pro-gpu/round-a-<시각>/
R=/var/log/t70pro-gpu/round-a-$(date +%Y%m%d-%H%M%S); mkdir -p "$R"; cd "$R" || exit 1
step() { echo "$(date +%T) $*" >> PROGRESS; sync; }

step 1-system
uname -a > uname.txt; cat /run/t70pro/gfx-mode > gfx-mode.txt 2>&1
dmesg > dmesg-boot.txt
dmesg | grep -i 'iommu_sec_pa_mode\|m4u_gz_sec_init\|pseudo\|mtee\|cmdq_sec_mtee_setup_context\|\[SEC\]' > dmesg-secure.txt
ls -l /dev/dma_heap/ > dma-heaps.txt
find /proc/device-tree -iname '*disp*sec*' -o -iname '*disp_mtee*' > dt-disp-sec.txt 2>&1
grep -rl 'arm,protected-memory-allocator' /proc/device-tree > dt-prot-alloc.txt 2>&1
find /proc/device-tree -name 'physical-memory-group-manager' > dt-pmgm.txt 2>&1
dmesg | grep -i esd > dmesg-esd.txt

step 2-decoder
/usr/libexec/t70pro/kms-video-check > kms-video-check.txt 2>&1     # H 에서는 읽기만

step 3-blob-caps            # Waydroid 세션이 떠 있을 때. 명령은 AOSP 표준이며 이 기기에서 되는지는 미확인
waydroid shell -- cmd gpu vkjson > blob-vkjson.json 2> blob-vkjson.err
waydroid shell -- dumpsys SurfaceFlinger > sf-dump.txt 2>&1
waydroid shell -- getprop > waydroid-props.txt 2>&1

step 4-capture-selftest
K=<kbjm-capture.sh 가 있는 폴더>; O=/home/phablet/kbjm; mkdir -p $O
ls /sys/kernel/debug/mali0/jm_capture > jm-capture-ls.txt 2>&1
"$K"/kbjm-capture.sh -o $O selftest "atoms=4" -- sleep 5
cat $O/selftest/status.txt >> PROGRESS; sync
```

0번(`selftest`)이 실패하면 기록 단계는 거기서 멈추고 `$O/selftest/` 와 `dmesg` 만 남깁니다. 통과하면 이어서(`kbase-capture.md` 3절 표 그대로):

```sh
S="sudo -u phablet env XDG_RUNTIME_DIR=/run/user/32011 WAYLAND_DISPLAY=wayland-0"   # 값은 기기에서 확인
B=/userdata/panvk-device-tests
V="env LD_LIBRARY_PATH=$B/lib VK_ICD_FILENAMES=<블롭 쪽 ICD json> VK_DRIVER_FILES=<블롭 쪽 ICD json>"
D="$V $B/bin/deqp-vk --deqp-archive-dir=$B/data --deqp-log-images=disable"

step 5-capture
"$K"/kbjm-capture.sh -o $O compositor "comm=<합성기 이름> atoms=20" -- sleep 10
"$K"/kbjm-capture.sh -o $O gears  "comm=es2gears atoms=40 skip_atoms=100" -- $S es2gears_wayland
"$K"/kbjm-capture.sh -o $O pvk-tri   "comm=pvk- atoms=0 max_mb=2048" -- $V $B/bin/pvk-tri tri
"$K"/kbjm-capture.sh -o $O pvk-smoke "comm=pvk- atoms=0 max_mb=2048" -- sh -c "cd $B/smoke && $V $B/bin/pvk-smoke"
"$K"/kbjm-capture.sh -o $O gs   "comm=deqp-vk atoms=0" -- $D --deqp-case=dEQP-VK.geometry.basic.output_10
"$K"/kbjm-capture.sh -o $O tess "comm=deqp-vk atoms=0" -- $D --deqp-case=dEQP-VK.tessellation.shader_input_output.patch_vertices_5_in_10_out
"$K"/kbjm-capture.sh -o $O xfb  "comm=deqp-vk atoms=0" -- $D --deqp-case=dEQP-VK.transform_feedback.simple.basic_1_256
"$K"/kbjm-capture.sh -o $O indirect "comm=deqp-vk atoms=0" -- $D --deqp-case=dEQP-VK.draw.renderpass.indirect_draw.indexed.indirect_draw.triangle_list
"$K"/kbjm-capture.sh -o $O dispatch "comm=deqp-vk atoms=0" -- $D --deqp-case=dEQP-VK.compute.pipeline.indirect_dispatch.gen_in_compute.empty_command
"$K"/kbjm-capture.sh -o $O occlusion "comm=deqp-vk atoms=0" -- $D --deqp-case=dEQP-VK.query_pool.occlusion_query.basic_conservative
"$K"/kbjm-capture.sh -o $O protected-vk "comm=deqp-vk atoms=0" -- $D --deqp-case=dEQP-VK.protected_memory.attachment.load_op.random.clear_1
```

- 블롭 Vulkan 을 glibc 프로그램에서 직접 부를 수 없으면(감싸개 ICD 만 되는 경우) 4번째 줄부터는 Waydroid 안의 같은 종류 앱으로 바꾸고 `comm=` 을 그 앱 이름으로 줍니다. `blob-vkjson.json` 의 장치 이름이 `Wrapper(…)` 가 아니라 `Mali-G57 MC2` 이면 블롭을 직접 부른 것입니다.
- 기록 중에는 화면을 켜 둡니다(기록 대기가 절전을 막을 수 있음). 필터 없는 기록은 `selftest` 한 번뿐입니다.
- 마지막으로 사용자가 H 구성에서 L1 영상을 재생하는 동안(소리가 나므로 음량을 먼저 낮춤):

```sh
step 6-l1-h
"$K"/kbjm-capture.sh -o $O l1-compose "comm=<합성기 이름> atoms=30" -- sleep 15
dmesg | grep -i 'svp\|sec_on\|sec_hnd\|mtee\|cmdq_mtee' > dmesg-l1.txt
logcat -d | grep -i 'mdp_fmt=\|ovl_idx\|#SVP\|secureMode=\|colorConvertPixelFormat' > logcat-l1.txt
waydroid shell -- dumpsys media.drm > media-drm.txt 2>&1
step done; du -sh "$R" $O >> PROGRESS; sync
```

**남길 것**: `$R` 전체와 `/home/phablet/kbjm` 전체. 기록 파일은 수십~수백 MB 가 될 수 있으니 가져오기 전에 `du -sh` 값을 사용자에게 말하고 허락받습니다.

**이 부팅이 답하는 것**: 블롭 Vulkan·GLES·EGL 실제 목록(1.1·1.2 표 대조, `MTK_FakeGpuName` 흔적), 디코더 출력 형식(`MM21` 뿐인지), `is_disable_map_sec`·`cmdq_mtee:1`·DT 의 `disp_sec` 노드 유무, 순정 MDP 출력 형식(`mdp_fmt=`)과 보안 층의 OVL 자리(`ovl_idx`), 블롭의 잡 사슬(Malloc vertex 대 Indexed vertex, `core_req`, JIT 값, GS·TS·XFB·간접의 준비 잡), L1 재생 중 합성기가 보호 영역을 외부 자원으로 가진 원자를 내는지.

### 3.2 부팅 B — K 구성(panfrost 한 번 부팅)

들어가기: `echo panfrost-once > /etc/writable/t70pro/gpu` 뒤 사용자가 재부팅. 다음 부팅에는 스스로 kbase 로 돌아옵니다.

```sh
#!/bin/sh
# 루트로 실행. 결과: /var/log/t70pro-gpu/round-b-<시각>/
R=/var/log/t70pro-gpu/round-b-$(date +%Y%m%d-%H%M%S); mkdir -p "$R"; cd "$R" || exit 1
step() { echo "$(date +%T) $*" >> PROGRESS; sync; }
snap() { cat /sys/kernel/debug/dri/0/state > "state-$1.txt" 2>&1; dmesg > "dmesg-$1.txt"; sync; }
B=/userdata/panvk-device-tests

step 1-system
cat /run/t70pro/gfx-mode > gfx-mode.txt; snap boot
modetest -M mediatek -p > modetest-planes.txt 2>&1; drm_info > drm-info.txt 2>&1
dmesg | grep -i panfrost > dmesg-panfrost.txt
$B/bin/<TL-02 의 매개변수 도구> > panfrost-params.txt 2>&1
$B/bin/panfrost_texfeatures > texfeatures.txt 2>&1
eglinfo > eglinfo.txt 2>&1; es2_info > es2-info.txt 2>&1
/usr/libexec/t70pro/kms-vulkan run vulkaninfo > vulkaninfo-panvk.txt 2>&1
/usr/libexec/t70pro/gralloc-check > gralloc-check.txt 2>&1

step 2-decode               # 세션 사용자로
sudo -u phablet /usr/libexec/t70pro/kms-video-check --decode
sudo -u phablet /usr/libexec/t70pro/kms-video-check --file <H.264 파일>

step 3-svb                  # 변환 서비스. 보통 버퍼부터
logcat -d -s securevideoblit > svb-logcat.txt
for a in "caps" "pattern --check" "pattern --tiled --check" "pattern --format YUYV --check" \
         "pattern --format XR24 --check" "pattern --rotation 90 --check" \
         "pattern --protected --size <패널 폭>x<높이>" "pattern --check --count 60"; do
  echo "== svb-tool $a" >> svb-tool.txt; svb-tool $a >> svb-tool.txt 2>&1; sync
done; snap svb
```

화면을 직접 쓰는 단계(합성기를 멈춤 — 사용자가 화면을 안 쓰는 때에, 사용자에게 먼저 알림):

```sh
step 4-secure-plane
systemctl stop lightdm
svb-tool pattern --protected --size <패널 폭>x<높이> --show 5 > svb-show.txt 2>&1; snap secure-show
#   눈으로: 색 막대가 보이는가. 안 보이면 한 번만: svb-tool pattern --protected --size … --show 5 --sec-ioctl
step 5-panvk
(cd $B && ./run-on-device.sh drivers/base-f68fa3c/panfrost_icd.json --quick --out "$R/panvk-quick")
(cd $B && ./run-on-device.sh drivers/base-f68fa3c/panfrost_icd.json --out "$R/panvk-full")
systemctl start lightdm
```

Lomiri 가 다시 뜬 뒤(세션 안에서):

```sh
step 6-session
journalctl -b | grep -i 'client buffers can be shown on plane\|no plane to show client buffers\|Selected rendering driver\|External images\|Passed-through client buffers' > mir-lines.txt
sudo -u phablet /usr/libexec/t70pro/kms-video-check --show <H.264 파일>      # glimagesink: MM21 을 panfrost 가 그리는지
#   사용자가: Qt5 앱으로 영상 재생(음량 낮춤) → 그동안
journalctl --user -u media-hub -b > media-hub.txt 2>&1; snap video
#   화면 끄기·켜기 한 번 → snap dpms
step done; du -sh "$R" >> PROGRESS; sync
```

- 보통 버퍼를 보호 취급시켜 구멍·평면 경로를 보는 단계(`MIR_PROTECTED_DMABUF_EXPORTERS=<그 버퍼의 exp_name>`)는 세션 환경 파일에 한 줄을 넣고 세션을 다시 띄워야 합니다. 시간이 남으면 6단계 뒤에 한 번만.
- Waydroid K 판이 준비됐으면 마지막에 넷플릭스 L1: `waydroid shell -- dumpsys media.drm` 의 L1, 화면의 영상, 셸 화면 캡처가 그 자리만 검정인지, `snap l1`.
- kbase 로 돌아온 뒤 한 번 더 `cat /sys/kernel/debug/dri/0/state` — `generic-kms=0` 이고 평소 화면·기존 L1 이 그대로인지(H 회귀).

**남길 것**: `$R` 전체, `~phablet/kms-video-*` 폴더, `/var/log/panvk-device-tests/`(따로 썼다면).

**이 부팅이 답하는 것**: `TEXTURE_FEATURES_0..3`(BC, ASTC decode mode), 작업 그룹·장벽 크기, 코히어런시, 드라이버 판 1.6; Mesa 가 이 기기에서 실제로 내는 GLES·EGL·Vulkan 목록; HWC 없이 보안 GCE 세션이 서는지(`secure-mode=1`, `secure-frames done` 증가, `err=0`); 보안 프레임의 커밋 왕복 시간(`frame N not done after 100 ms` 줄 수); 두 층 전체 화면에서 `DSI_UNDERRUN`; 벤더 MDP 라이브러리를 HWC 밖에서 부를 수 있는지; 할당기가 kbase 없이 도는지; V4L2 디코더를 우분투 쪽에서 쓸 수 있는지와 협상 결과(`DMA_DRM`, `NV12:0x0b00000000000001`); PanVK 첫 실기 결과.

### 3.3 이 회차로는 안 되고 다음으로 넘어가는 것

- XFB·GS·TS 의 실기 dEQP(MV-03·04·08 이 끝난 뒤), GL 간접 그리기(GL-01).
- 완료 시점 훅이 필요한 질문(TL-04): GPU 가 고쳐 쓴 뒤의 잡, 타일러 힙 Top/Bottom 변화, 타일러 서술자 둘의 쓰임.
- `regions=all` 로 한 번 더 받아야 하는 것: JIT 영역 내용.
- 순정 부팅(안드로이드)에서만 되는 것: OpenCL 버전 문자열, EGL config 목록, 순정 `eglQueryString` 전체.

---

## 4. 위험과 저장소 위생

### 4.1 위험

1. **벤더 MDP 라이브러리를 HWC 밖에서 부르는 것**(VD-01)이 L1 일정에서 가장 큰 위험입니다. 정적으로 읽을 수 있는 것은 맞췄지만(객체 크기 0x15b40 등) sphal 적재·화질 서비스·속성 의존은 기기에서 처음 압니다.
2. **HWC 없이 보안 GCE·GenieZone 경로를 쓰는 것은 처음**입니다. 커널이 스스로 한다는 것은 소스로 확인했지만 TEE 안의 동작(핸들→주소 변환, OVL0_2L 두 층 모두 받아 주는지)은 볼 수 없습니다. `cmdq_mtee` 값이 1 이 아니면 보안 GCE 호출이 아무 일 없이 0 을 돌려줍니다.
3. **푸시되지 않은 작업 트리가 많습니다.** 지우면 사라집니다(빌더 정리 규칙의 "푸시·병합이 끝나면 지운다"보다 "원격에 없는 것은 지우지 않는다"가 먼저): `~/src/wt/kdm-kms-secure`(원격에 없음을 오늘 확인), 그리고 노트 기준으로 푸시 전인 `kernel-panfrost-uapi`, `kmod-kbase-capture`, `mir2-kms-l1`, `qtmir-kms-video`, `secure-video-blit`, `media-hub-kms`, `port-kms-video`, `mesa-feat/wt/jm-draw-core`, `mesa-panvk-vm`.
4. **합칠 때 겹치는 파일**: 커널 `mtk_drm_crtc.c`·`mtk_drm_plane.c`(kms-flip·kms-modules·kms-secure), 포트 `host/build-debs.sh` 의 꾸러미 목록 줄과 `host/build-rootfs.sh` 의 `extra_packages` 줄(kms-video·kms-vulkan·kms-modules), Mesa `panvk_vX_physical_device.c`(기능마다 한 줄씩).
5. **두 커널 모듈의 짝**: `mediatek_drm_v1.ko` 만 새것이면 보안 가져오기가 실패합니다. 구조체 어긋남(KD-03) 때문에 v1 머리 파일의 앞부분에 칸을 넣으면 H 의 L1 까지 깨집니다.
6. **기록기가 앱을 멈춥니다**: 원자마다 덤프 대상 전체를 다시 읽고 해시합니다(원자당 수십~수백 ms 가능 [추론]). 블롭의 펜스 기다림 한도에 걸려 동작이 달라질 수 있으니 0번 회차의 dmesg 에서 fence timeout 줄을 봅니다. 기기 커널에는 잠금 검사가 꺼져 있어 "돌았다"가 "잠금이 옳다"의 증명은 아닙니다.
7. **품 어림의 근거가 약한 곳**: MV-04(옮기기 전제가 깨짐), MV-08(20~30일 대 2~3달), GL-02·03, KP-04. 기반(MV-01)이 끝난 뒤 다시 잡습니다.
8. **shim 은 GPU 일을 실행하지 않습니다.** "기기 없이" 확인은 Crash·assert·잡 덤프까지이고 그림이 맞는지는 전부 기기 몫입니다. PanVK v9 는 아직 한 번도 실기에서 돌지 않았습니다.
9. **블롭 쪽 추론이 섞인 곳**: GS·TS·XFB 의 실행 순서(이름·리플렉션까지만 증명), 그리기 묶기, 파일럿의 뜻, Indexed vertex 를 언제 쓰는지. 기록(부팅 A)이 오기 전에는 설계 근거로 삼지 않습니다.
10. **보호 영상이 둘 이상이거나 회전 애니메이션 중**이면 지금 구현은 검정으로 물러납니다(평면이 둘뿐). 순정과의 차이로 남습니다.

### 4.2 저장소에 들어가면 안 되는 것 (법률 자문은 아님)

- **블롭 바이너리와 역어셈블 결과**: `<scratchpad>/blob/` 의 `bin/`, `disasm/`(특히 `helpers/`·`helpers-full/` — 블롭 안의 도우미 프로그램 158개는 블롭의 코드입니다), `index/`, `tools/` 아래의 덤프. 어느 Git 저장소에도, 커밋 설명에도 넣지 않습니다. 빌더에 복사했다면 `~/scratch` 에서만 쓰고 지웁니다.
- **블롭 도우미의 식·명령어 순서를 옮겨 적지 않습니다.** 구현은 Mesa 의 `libpan`·`src/poly` 와 upstream 참고 가지에서 가져오고, 블롭에서는 "하드웨어·ABI 사실"(어느 칸에 무엇을 쓰는가, 잡 종류, 한계값, ioctl 번호, 구조체 크기)만 씁니다. 다른 사람의 코드를 옮길 때는 커밋 설명에 출처(작성자·MR·커밋).
- **커밋 설명·주석**: "순정 드라이버가 이 칸에 이 값을 쓰는 것을 관찰" 수준으로 적고, 디스어셈블리 줄이나 블롭 함수 본문을 붙이지 않습니다. 노트에도 증거로 몇 줄 이상은 두지 않습니다.
- **기록 파일(`.kbjm`)과 그 해독 결과**: 앱의 GPU 메모리(텍스처, 블롭이 컴파일한 셰이더 기계어)가 들어 있습니다. 저장소에 넣지 않고 스크래치패드에만 둡니다. 기록기는 보호 영역과 가져온 버퍼를 읽지 않습니다(두 번 검사) — 이 규칙은 TL-04 의 새 훅에서도 그대로여야 합니다.
- **보호 경로에서 하지 않는 것**: 보호 버퍼의 mmap·`MAP_DUMB`·GETFB2·내보내기 시도, 보호 재생 중 드라이버 CWB 캡처, 보통 모드 GPU 로 보호 메모리 읽기, TEE·OEMCrypto·키박스·보안 수준에 손대기. `kernel-overlay-followups.md` 10절 6번의 mmap·`MAP_DUMB`·GETFB2 확인은 이 규칙과 어긋나므로 이 문서의 회차에서 뺐습니다. 거절 경로는 소스(`sec_buf_region_ops` 에 `.mmap` 없음, `82f1b71`)와 debugfs `state` 로 봅니다. 채우지 않은 보안 버퍼를 화면에 올리지 않습니다.
- **secure-video-blit**: 벤더 머리 파일을 넣지 않았고 `dp_abi.h`·`tests/fake-dp` 는 다시 적은 것이라고 파일 머리에 밝혀 두었습니다. 공개 저장소로 낼지는 소유자가 정합니다.
- **서명 키·프리빌트**: 컴파일 확인용으로 풀어 둔 Kleaf 준비 트리에는 `mtk_signing_key.pem` 사본이 들어 있습니다(두 번 다 지웠다고 기록됨). 다시 풀 때도 `~/scratch` 에서만, 끝나면 삭제. 툴체인·순정 이미지·vendor 추출본은 저장소에 올리지 않습니다.
- **공개 포크로의 푸시**: `mesa-feat/base` 의 `origin` 은 공개 GitHub 포크입니다. 거기서 직접 푸시하지 않고 정해진 절차로만 올립니다.
- **출시 빌드**: `CONFIG_MALI_MTK_JM_CAPTURE` 는 뺍니다(TL-09).

---

## 5. 먼저 할 열두 가지

| # | 티켓 | 영역 | 우선 | 품 |
|---|---|---|---|---|
| 1 | KD-01 보안 평면 커널 가지 합치기·전체 빌드·푸시 (KD-02 검수 먼저) | 커널 mediatek DRM | P0 | 1일 |
| 2 | MQ-01 Mir·qtmir 올리고 함께 빌드 (MQ-02 K 환경 값 포함) | Mir/qtmir | P0 | 1일 |
| 3 | VD-01 보안 MDP 변환 서비스 저장소·Soong 빌드 | 영상 | P0 | 1일 |
| 4 | WD-01 Waydroid hwcomposer 보호 층을 linux-dmabuf 로 (WD-02 가 전제) | Waydroid | P0 | 2~4일 |
| 5 | VD-02 media-hub 포크 올리기 → 포트 `kms-video` | 영상 | P0 | 2~3시간 |
| 6 | TL-01 kbase 기록기 결함 고치고 합치기 | 도구 | P0 | 4~8시간 |
| 7 | TL-03 회차 스크립트 두 개 (TL-02 매개변수 도구 포함) | 도구 | P0 | 6시간 |
| 8 | KP-01 panfrost uAPI 1.6 전체 빌드·이미지 | 커널 panfrost | P0 | 4시간 + 빌드 |
| 9 | MV-01 v9 그리기 기반 4단계 | PanVK | P0 | 12~20일 |
| 10 | MV-02 인스턴스 속성 오프셋 누적 결함 | PanVK | P0 | 1~2일 |
| 11 | MV-03 transform feedback | PanVK | P0 | 10~15일 |
| 12 | MV-04 geometryShader (JM 잡 사슬을 새로) | PanVK | P0 | 15~25일(다시 어림) |

그다음 차례: GL-01(GL 간접 그리기를 GPU 도우미로, 3~5일), MV-06(타임스탬프, KP-01 과 같은 이미지에), GL-04(ASTC 판정 비트, 4시간).
