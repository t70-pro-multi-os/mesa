# PanVK v9(JM) 오늘 밤 작업 계획 — T70 Pro Mali-G57

작성 2026-12-02 새벽. 읽고 조사만 했다(기기 접근·푸시·커밋 없음).
읽은 것: `REPORT.md`, `gsts-plan.md`, 포크 `t70-pro-multi-os/mesa` 의 `panvk-v9`(`f68fa3c`) 소스
(`src/panfrost/vulkan` 의 `jm/`·`csf/`·공용 `panvk_vX_*`, `src/panfrost/libpan`, `src/poly`, `genxml/v9.xml`),
업스트림 MR !40244(v9 초안)·!43359(XFB, 미병합)·`olivia/mesa` 의 `panvk/xfb-queries` 가지, 공유 영역
`/home/builder/src/wt/mesa-feat` 의 `build.sh`·`run-shim.sh`·`pandecode-check.sh`·`shim-env.sh`.
`blob/notes/vulkan-caps.md` 와 `blob/PARITY-TICKETS.md` 는 이 계획을 쓸 때 아직 없었다
(`blob/` 아래는 빈 폴더뿐). 블롭 값은 `gpu-probe-rc8.txt` 에 남은 것만 썼다.

표시: **[소스]** 코드를 직접 읽어 확인, **[추정]** 근거가 약함, **[기기]** 기기에서만 확인 가능.

---

## 0. 한눈에

- 기반 작업 4개를 **순서대로** 합친 뒤, 기능 작업 14개를 각자 worktree 에서 **동시에** 한다.
- 기반과 무관해서 **지금 바로 시작해도 되는 작업**: `wsi`, `formats-bc`, `robustness2`,
  `dxvk-feature-audit`, `zink-bringup`(시험 틀과 요구표 부분), `hw-hardening`(점검·도구 부분).
- 오늘 밤 합격 기준(모든 작업 공통): 경고 없이 빌드, `meson test --suite panfrost` 통과,
  G57 shim 에서 해당 dEQP 묶음이 Crash·Timeout·assert 없음, `run-shim.sh --trace` 의 pandecode 가
  모든 잡 체인을 오류 없이 해독, 반대 입장 코드 검토에서 막는 문제 없음.
  **그 밖의 모든 것(픽셀·계산 결과·순서 보장)은 "기기에서 확인" 으로 표시한다.** shim 은 GPU 일을
  실행하지 않으므로 렌더링 사례의 Fail 은 정상이다.

### 코드에서 확인한 사실(계획의 근거) [소스]

1. `jm/panvk_vX_cmd_draw_valhall.c` 의 `panvk_cmd_draw()` 는 그리기 하나를 레이어마다
   `MALLOC_VERTEX` 잡 하나로 낸다. 간접 그리기는 레이어마다 보조 잡 하나
   (`panlib_draw_indirect_helper` / `panlib_draw_indexed_indirect_helper`, `libpan/draw_helper.cl` 의
   `#elif PAN_ARCH == 9` 구역)가 잡을 고치고, 그리기는 의존 칸 1로 보조 잡을 기다린다.
   `drawCount == 1` 만 된다(`assert(drawCount == 1)`).
2. 셰이더 쪽 GS 준비는 **아키텍처 구분이 없다**: `panvk_vX_shader.c` 의 `MESA_SHADER_GEOMETRY` 분기가
   `poly_nir_lower_gs` 로 main·pre·count·rast 네 변형을 만들고, VS 는 `needs_compute_vs` 일 때
   `PANVK_VS_VARIANT_SW`(계산판)를 만든다. v9 에서 막힌 것은 그리기 조립뿐이다
   (`has_geometry_shaders()` 의 `PAN_ARCH != 9`).
3. CSF 의 GS 조립은 `csf/panvk_vX_cmd_draw.c` 의 `prepare_poly()`(772~893줄),
   `prepare_poly_shader_desc()`(463~552), `launch_gfx_cs()`(3319), `unroll_restart()`(3355),
   `launch_gs()`(3415~3577), `panvk_cmd_draw()`(3951~) 이다. count·pre 변형은 트리에서 아직 안 쓴다
   (`UNUSED`, "xfb/queries 에만 필요"). 다중 그리기·멀티뷰는 `assert` 로 막혀 있다.
4. `libpan/geometry.cl` 의 `panlib_unroll_restart`, `panlib_gs_setup_indirect` 는 `#if PAN_ARCH >= 10`.
   `libpan/indirect_dispatch.cl` 에는 v9 길이 이미 있다(계산 잡의 workgroup 개수를 GPU 에서 고침).
5. 폴리 힙(`dev->poly_heap`)은 JM 에서 장치 생성 때 이미 만든다(`panvk_vX_device.c`,
   `ALLOC_ON_FAULT`). 힙 바닥 초기화 잡도 JM 용이 있다(`jm/panvk_vX_cmd_buffer.c` 의
   `cmd_init_poly_heap`, `WRITE_VALUE`). Bifrost 는 간접 그리기 약 5×1024 잡마다 배치를 끊어 힙을 되돌린다.
6. 트리에는 XFB 가 **없다**(CSF 포함). `VK_EXT_transform_feedback`·`VK_EXT_primitives_generated_query`
   는 확장 표에 없고, `nir_intrinsic_ro_to_rw_poly` 처리도 panfrost 쪽에 없다.
   !43359 는 poly 를 쓰지 않는 다른 설계(CPU 쪽 개수 세기, 간접 그리기 미지원)라 **따르지 않는다**.
   참고할 것은 `olivia/mesa` 의 `panvk/xfb-queries`(통과 GS `71b0ce77`, count·prefix-sum·pre 연결
   `03c7ded5`, XFB 상태 `4ef5684a`, `ro_to_rw_poly` `ff58a09b`, ByteCount `539be5fc`, 쿼리 `6540cafa`,
   스트림 `ab72d011`, GS 다중 그리기 `10da95a7`)이다. 낡은 기준(2025-11) 위의 작업 가지이므로
   그대로 체리픽하지 말고 옮겨 쓰고, 커밋 글에 출처를 남긴다.
7. `tessellationShader` 는 PanVK 전체에 구현이 없다. `gfx.tcs`/`gfx.tes` 상태 칸과 서술자 준비
   (`prepare_tcs_desc`/`prepare_tes_desc`)만 있다. 참고 구현은 Honeykrisp(`src/asahi/vulkan/hk_cmd_draw.c`).
8. JM 쿼리는 가림(occlusion)만 된다. `CmdWriteTimestamp2` 는 `panvk_stub()`. 가용 표시는
   `WRITE_VALUE` 잡이 GPU 에서 쓴다(그래서 shim 에서는 `wait` 사례가 `DEVICE_LOST`).
   v9 `Write Value Type` 에 `System Timestamp`(2)가 있다.
9. `robustBufferAccess2 = PAN_ARCH >= 11`. SSBO 저장·원자 연산만 `nir_lower_robust_access` 로 검사하고
   읽기는 하드웨어 서술자 범위 검사에 맡긴다.
10. `textureCompressionBC` 는 BC1~BC7 **전부**가 `TEXTURE_FEATURES0` 에 있어야 켜진다.
    shim 은 `~0` 을 돌려주므로 "BC 일부 없음" 경로가 shim 에서 안 보인다.
    `src/vulkan/runtime` 의 흉내 도우미는 ETC2·ASTC 뿐이다(BC 없음). CPU 해독기는 `src/util/format` 에 있다.
11. `panvk_wsi.c` 는 `wsi_device_init(..., display_fd = -1, ...)`. 그래서 `VK_KHR_display` 는
    `VK_EXT_acquire_drm_display` 로 fd 를 받았을 때만 쓸 수 있다. 렌더 노드와 KMS 카드가 다른 SoC
    (panfrost + mediatek)용 처리가 없다.
12. v9 `Primitive` 서술자에 `Layer index enable`, `Scissor array enable` 비트가 있다.
    `Scissor array enable` 은 Mesa 어디에서도 쓰지 않는다 → 뜻을 모른다. **쓰지 않는다.**

### 읽다가 찾은 결함(기능 작업과 별개, `hw-hardening`·기반에서 고침) [소스]

- **명령 버퍼 재제출 시 인스턴스 속성 오프셋이 두 번 더해진다**: `panlib_patch_instance_attribs()` 가
  `*offset += first_instance * stride` 로 고친다. 배치를 다시 내면(`batch->issued` 경로) 헤더는
  되돌리지만 속성 서술자는 그대로라 누적된다. → 원래 오프셋 표를 따로 두고 `base + ...` 로 써야 한다.
- `jm/panvk_vX_cmd_dispatch.c` 의 `cmd_dispatch()` 가 같은 잡을 `batch->jobs` 에 두 번 넣는다
  (`util_dynarray_append` 2회). 지금은 해가 없어 보이나 재제출 초기화 코드와 함께 정리.
- `cmd_dispatch_prepare_tls()` 가 `batch->tlsinfo.wls.size` 를 **덮어쓴다**(최댓값이 아님).
  렌더 배치 안에 WLS 를 쓰는 계산 잡(prefix-sum, 재시작 풀기)이 섞이면 틀린다 → `jm-poly-chain` 에서 고침.
- 간접 색인 그리기에서 색인 범위를 검사하지 않는다(v9 는 색인 버퍼 크기 칸이 없음) → `jm-gpu-params` 의
  보조 커널이 개수를 범위로 자른다.

---

## 1. 작업 환경 약속

- 빌드: `orb -m builder -u builder bash -c '/home/builder/src/wt/mesa-feat/build.sh <src> <build>'`
  (ccache 공유, `nice`, `-j4`, 동시 3칸). **직접 ninja 를 여러 개 돌리지 말 것.**
- worktree: `/home/builder/src/wt/mesa-feat/wt/<key>`, 가지 `feat/<key>`, 빌드 `…/build/<key>`.
- shim: `run-shim.sh <build> '<dEQP 글롭>'`, 한 사례 추적 `run-shim.sh --trace <build> <사례>`
  (pandecode-check 자동). 큰 묶음은 `FRACTION=N`.
- `build.sh` 기본 구성은 `-Dplatforms=` (없음), `-Dgallium-drivers=panfrost` 이다.
  `zink-bringup` 은 `MESON_ARGS='-Dgallium-drivers=panfrost,zink'`, `wsi` 는
  `MESON_ARGS='-Dplatforms=wayland'` 로 **자기 빌드 폴더를 처음 만들 때** 넘긴다.
- GS·XFB 시험은 driconf 를 환경 변수로 켠다: `panvk_enable_gs_xfb=true`.
- 커밋: 작게, 하나하나 빌드됨, 프로젝트 작성자 정보,
  제목은 업스트림 방식(`panvk/jm: …`, `pan/libpan: …`), 마지막 줄
  `Co-Authored-By: Claude Fable 5.2 <noreply@anthropic.com>`. 경로를 지정해서 add. 푸시·amend·force 금지.
  업스트림 MR·다른 드라이버에서 온 코드는 커밋 글에 출처(작성자·MR·커밋).
- 블롭 코드는 베끼지 않는다(하드웨어 사실만).

### 충돌을 줄이는 규칙

1. **새 기능은 새 파일에.** `jm/panvk_vX_cmd_draw_valhall.c` 에는 호출 한두 줄만 넣는다.
   CL 커널도 기능마다 새 `.cl`(`libpan/meson.build` 의 목록에 한 줄).
2. `panvk_vX_physical_device.c` 는 **자기 기능 줄만** 바꾼다(줄 정리·재배열 금지). 여러 작업이
   한 줄씩 건드리므로 합칠 때 사소한 충돌은 난다.
3. `jm/panvk_cmd_buffer.h`·`panvk_cmd_draw.h` 의 상태 구조체에는 자기 기능 이름의 하위 구조체로 추가.
4. 공용 파일을 꼭 고쳐야 하면 작업 메모에 적는다(아래 표의 "겹침").

---

## 2. 기반 작업(이 순서로 합침, 각 단계는 앞 단계 위에)

### F1 `jm-draw-core` — v9 그리기 경로를 단계로 나누고 잡 고치기 규칙을 정함 (P0)

기능 변화 없음. 뒤의 모든 그리기 작업이 같은 함수를 고치지 않게 하는 것이 목적.

- `panvk_cmd_draw()`(valhall, 1112~1302줄)를 둘로 나눈다:
  `jm_draw_prepare()`(fb·TLS·서술자·blend·ZSD·sysval·DCD — 그리기 인자와 무관한 것)와
  `jm_draw_emit()`(레이어 반복: FAU, 타일러 컨텍스트, `MALLOC_VERTEX`, 체인 추가).
- 하드웨어 VS 를 `cmdbuf->state.gfx.vs` 에서 직접 꺼내지 말고 공용 접근자로:
  `get_hw_vs()`(`panvk_cmd_draw.h` 368줄), CSF 의 `get_hw_vs_desc_state()`·`hw_vs_push_uniforms_dirty()`
  (csf 554~590줄)를 JM 에 옮긴다. GS rast 변형·TES 가 끼어들 자리.
- 새 헤더 `jm/panvk_cmd_jobs.h`: `panvk_jm_reserve_jobs(cmdbuf, n)`(잡 번호 16비트 한계에서 배치 끊기 —
  지금 열려 있는 검사 대체), `panvk_jm_add_job()`(`pan_jc_add_job` + `batch->jobs` 추가를 한 번에;
  dispatch 의 이중 추가 정리), 그리고 **고쳐지는 잡의 규칙**을 주석으로 못 박는다:
  고치는 잡은 `Suppress Prefetch`, 고쳐지는 타일러 잡은 의존 칸 1(칸 2는 타일러 사슬이 덮어씀).
- CL 쪽 공용 헤더 `libpan/jm_patch.h`(v9): `panlib_patch_malloc_vertex_job()` 를 `draw_helper.cl` 에서
  옮기고, 잡 종류를 `Null` 로 바꾸는 `panlib_jm_job_set_enabled()`, 조건 값 읽기
  `panlib_jm_predicate_pass(pred_addr, inverted)`(주소 0 이면 항상 통과)를 둔다.
  모든 v9 고치기 커널이 `pred_addr`/`pred_inverted` 인자를 받게 한다(이 작업에서는 항상 0).
  → `cond-render` 가 다른 작업의 커널을 다시 고칠 필요가 없어진다.
- `rasterizer_discard` 조기 반환을 "래스터 잡만 건너뜀" 깃발로 바꾼다(부작용 있는 단계가 생길 때를 위해;
  지금은 부작용이 없으므로 결과는 같다).
- 주 파일: `jm/panvk_vX_cmd_draw_valhall.c`, `jm/panvk_cmd_buffer.h`, 새 `jm/panvk_cmd_jobs.h`,
  `jm/panvk_vX_cmd_dispatch.c`, `jm/panvk_vX_cmd_precomp.c`, `libpan/draw_helper.cl`, 새 `libpan/jm_patch.h`.
- 확인: `dEQP-VK.draw.renderpass.{simple_draw,indexed_draw,indirect_draw,instanced}.*`,
  `dEQP-VK.multiview.masks.*`, smoke. 기준 빌드와 pandecode 잡 종류 집계가 같아야 한다.

### F2 `jm-gpu-params` — GPU 쪽 그리기 인자 고치기를 일반화 (P0)

- v9 보조 커널을 **배열 커널 하나**로 바꾼다: `panlib_draw_indirect_array_helper`
  (`panlib_1d(draw_count)` 로 실행, 호출 하나가 그리기 하나). 인자: 잡 배열 주소·간격·그리기당 잡 수(레이어),
  명령 주소·간격(간격 0 = 같은 명령을 모든 잡에), 개수 버퍼 주소(없으면 싱크)·`max_draw_count`·시작 번호,
  색인 버퍼 주소·크기 로그·**범위(요소 수)**, FAU 배열 주소·간격·`first_vertex`/`base_instance`/`draw_id`
  위치, 속성 서술자 배열·간격·간격 표·마스크, `pred_*`.
  - 개수 0 → `Null` 잡. 개수 버퍼보다 뒤 → `Null`.
  - 색인 개수를 `range_el - firstIndex` 로 자른다(v9 색인 범위 검사, maintenance6 null 색인 버퍼의
    간접 그리기도 여기서 해결).
  - 속성 오프셋은 **멱등**으로(`base + first_instance * stride`; 위의 재제출 결함 수정).
- 레이어 반복이 레이어마다 보조 잡을 내는 것을 없앤다: 보조 잡 하나가 모든 레이어의 잡을 고친다.
- "만들어진 그리기" 원천을 받는다: 명령이 `poly_geometry_params.draw`(`struct poly_indirect_draw`,
  5워드, `VkDrawIndexedIndirectCommand` 와 같은 배치)이고 색인 버퍼가 힙(색인 4바이트, 재시작 켬)인 경우.
- 그리기마다 다른 FAU·VS 드라이버 세트가 필요할 때는 공용 코드의 반복 인자를 쓴다
  (`cmd_prepare_gfx_push_uniforms(..., repeat)`, `cmd_prepare_shader_res_table(..., repeat_count)`,
  `gfx.vs.desc_repeat_count` — CSF 가 이미 쓰는 방식, csf 420~460·3682~3780줄 참고).
- 이 작업에서는 기존 `drawCount == 1` 간접 그리기만 새 커널로 옮긴다(N=1). 기능 노출은 `mdi`.
- 주 파일: `libpan/draw_helper.cl`(v9 구역), `libpan/jm_patch.h`, `jm/panvk_vX_cmd_draw_valhall.c`.
- 확인: `dEQP-VK.draw.renderpass.indirect_draw.*`, `dEQP-VK.multiview.draw_indirect*`,
  `dEQP-VK.draw.renderpass.vertex_attribute_divisor.*`, `--trace` 로 보조 잡 1개 + 레이어 수만큼의
  `MALLOC_VERTEX`, `Suppress Prefetch` 확인.

### F3 `jm-poly-chain` — 렌더 배치 안의 계산 잡과 poly 사슬(숨긴 채로 기본 GS) (P0)

- 새 파일 `jm/panvk_vX_cmd_draw_poly.c`(+ `jm/panvk_cmd_poly.h`).
- `jm_launch_gfx_cs()`: 그래픽 서술자 상태·그래픽 sysval FAU 로 `COMPUTE` 잡을 **현재 렌더 배치의
  `vtc_jc`** 에 넣는다(CSF `launch_gfx_cs()` 와 `jm/panvk_vX_cmd_dispatch.c` 의 v9 PAYLOAD 구역을 본뜸;
  PAYLOAD 채우기는 공용 함수로 뽑아 dispatch·precomp·여기서 같이 쓴다).
- poly 단계용 서술자: CSF 의 `prepare_poly_shader_driver_set()`/`prepare_poly_shader_desc()`/
  `prepare_gs_desc()`/`prepare_tcs_desc()`/`prepare_tes_desc()` 를 옮긴다.
- `prepare_poly()` 이식(vp·gp 초기화와 올리기, 직접 그리기의 정점 출력 버퍼, 정적 색인 토폴로지 올리기).
  `cmd_prepare_draw_sysvals()` 가 이미 `poly.vertex_params`/`poly.geometry_params` 를 넣는다.
- `libpan/geometry.cl`: `panlib_unroll_restart`, `panlib_gs_setup_indirect` 를 v9 에서도 빌드.
  v9 전용 **합친 설정 커널** `panlib_gs_setup_indirect_jm` 를 권한다: `poly_gs_setup_indirect()` 를 부르고
  그 자리에서 SW VS 잡·GS 잡의 workgroup 개수와(prefix-sum 이 아닐 때) 그리기 잡까지 고친다
  → 간접 GS 그리기의 추가 잡이 "설정 → SW VS → GS main → 그리기" 로 끝난다.
- 사슬 순서를 **단계 함수의 나열**로 짠다(뒤 작업이 한 줄씩 끼울 수 있게):
  `poly_stage_heap_init` → `poly_stage_setup_indirect` → (자리: tess) → `poly_stage_sw_vs` →
  (자리: gs count / prefix-sum / pre) → `poly_stage_gs_main` → `poly_stage_draw`.
  계산 잡끼리는 의존 칸 2로 일렬, 마지막 계산 잡 → 그리기는 칸 1.
- TLS/WLS: `cmd_dispatch_prepare_tls()` 가 배치 안에서 **최댓값을 유지**하게 고친다.
- 힙: `cmd_init_poly_heap(cmdbuf, &job_id)` 재사용, Bifrost 처럼 일정 잡 수마다 배치를 끊고
  `uses_poly_heap = false`.
- 게이트: `has_geometry_shaders()` 에서 `PAN_ARCH != 9` 를 빼고 driconf(`panvk_enable_gs_xfb`)만 본다.
  즉 **기본은 계속 숨김**. 이 작업의 범위는 "직접 그리기 + 정적/동적 모양 + 간접 1회" 의 기본 경로.
- 주 파일: 새 `jm/panvk_vX_cmd_draw_poly.c`·`jm/panvk_cmd_poly.h`, `jm/panvk_vX_cmd_draw_valhall.c`(호출),
  `jm/panvk_vX_cmd_dispatch.c`, `libpan/geometry.cl`, `src/panfrost/vulkan/meson.build`,
  `panvk_vX_physical_device.c`(게이트 한 줄).
- 확인(`panvk_enable_gs_xfb=true`): `dEQP-VK.geometry.{basic,input,emit,varying}.*` 가 충돌 없이 끝남,
  `--trace` 에서 COMPUTE(SW VS) → COMPUTE(GS) → MALLOC_VERTEX 순서와 의존이 맞음.

### F4 `jm-query-core` — JM v9 쿼리 틀 (P0)

기능 노출 없음. `queries` 와 `xfb` 가 같은 파일을 동시에 뜯지 않게 하는 것이 목적.

- `panvk_vX_query_pool.c`·`panvk_query_pool.h`: v9 에서 쓸 종류(TIMESTAMP, PIPELINE_STATISTICS,
  TRANSFORM_FEEDBACK_STREAM, PRIMITIVES_GENERATED)의 보고 칸 수·배치(`#if PAN_ARCH >= 10` 구역 일반화;
  가용 표시는 JM 방식인 `available_mem` 유지).
- `jm/panvk_vX_cmd_query.c`: Begin/End 를 종류별 함수 표로. "GPU 가 더하는 계수기" 공통 형태
  (Begin 이 보고 칸을 0으로, 그리기 때 커널이 더함, End 가 가용 표시).
- `libpan/query_pool.cl`: 64비트 더하기 커널 `panlib_query_add`, 복사·초기화 커널이 여러 보고 칸을 처리.
- 상태: `panvk_cmd_query.h` 에 v9 용 쿼리 상태, `panvk_vX_cmd_meta.c` 저장·복원(메타 그리기는 세지 않음).
- 주 파일: 위 넷 + `panvk_cmd_draw.h`.
- 확인: `dEQP-VK.query_pool.occlusion_query.*` 가 기준과 같음(shim 의 `wait` 사례 Crash 는 기준에도 있음).

---

## 3. 기능 작업(기반이 합쳐진 뒤 동시에)

크기: S(반나절 안), M, L, XL(오늘 밤 안에 끝나기 어려움 — 단계별 커밋으로 끊는다).

| 키 | 순위 | 크기 | 필요한 기반 | 겹침 |
|---|---|---|---|---|
| `mdi` | P0 | M | F2 | `draw_helper.cl` v9 구역(F2 뒤 혼자 씀) |
| `cond-render` | P0 | M | F1 | dispatch, meta |
| `xfb` | P0 | L | F3, F4 | poly 사슬 단계 한 줄, `gs` 와 rast 변형 |
| `gs` | P0 | L | F3 | poly 사슬, `panvk_vX_shader.c` GS 분기 |
| `tess` | P1 | XL | F3 | poly 사슬, shader |
| `raster-clip` | P1 | L | F3(다면 모드만) | shader, `src/poly` 통과 GS |
| `multi-viewport` | P1 | M | F1 | 그리기 반복(레이어 반복 옆) |
| `robustness2` | P0 | M | 없음(색인 부분은 F2) | shader |
| `queries` | P1 | M | F4 | `jm/panvk_vX_cmd_query.c` |
| `formats-bc` | P1 | L | 없음 | image·format, shim |
| `dxvk-feature-audit` | P2 | S | 없음 | 기능 표 몇 줄 |
| `zink-bringup` | P1 | M | 없음(판올림은 xfb·cond-render 뒤) | 거의 없음 |
| `wsi` | P1 | M | 없음 | 없음 |
| `hw-hardening` | P0 | M | F1 뒤 권장 | 그리기 파일 작은 수정 |

### `mdi` — multiDrawIndirect, drawIndirectCount (P0)

- `CmdDrawIndirect`/`CmdDrawIndexedIndirect` 의 `drawCount > 1`, `CmdDrawIndirectCount`/
  `CmdDrawIndexedIndirectCount` 를 F2 의 배열 커널로: `maxDrawCount × 레이어` 개의 `MALLOC_VERTEX` 를
  미리 깔고 보조 잡 하나가 전부 고친다(남는 것은 `Null`).
- `gl_DrawID`: `panvk_vX_shader.c` 의 `nir_intrinsic_load_draw_id`(지금 v10 미만은 0 고정)를 v9 에서
  sysval(`vs.draw_id`)로. 그리기마다 FAU 사본.
- 노출: `multiDrawIndirect`, `drawIndirectCount`, `KHR_draw_indirect_count`, `maxDrawIndirectCount`.
- dEQP: `dEQP-VK.draw.renderpass.indirect_draw.*`, `dEQP-VK.draw.renderpass.shader_draw_parameters.*`,
  `dEQP-VK.draw.dynamic_rendering.primary_cmd_buff.indirect_draw.*`,
  `dEQP-VK.api.command_buffers.many_indirect_draws_on_secondary`, `dEQP-VK.multiview.draw_indirect*`.
- 함정: 잡 번호 16비트 → `maxDrawCount` 가 크면 묶음으로 나눠 묶음마다 보조 잡(시작 번호 인자).
  잡 384바이트 × N × 레이어의 메모리. 비용이 실제 개수가 아니라 `maxDrawCount` 에 비례.
  `stride` 가 명령 크기보다 클 수 있음. 개수 버퍼는 `min(count, maxDrawCount)`.

### `cond-render` — VK_EXT_conditional_rendering (P0)

- 상태·진입점: 새 `jm/panvk_vX_cmd_cond_render.c`(CSF 의 39줄짜리 파일을 본뜸), `jm/panvk_cmd_buffer.h`.
- 그리기: 조건이 켜져 있으면 F1 의 `pred_*` 를 채운다. 보조 잡이 없는 직접 그리기는 새 커널
  `panlib_jm_predicate_jobs`(잡 주소 표를 받아 실패 시 `Null` 로)로. 그리기마다 커널 하나는 비싸므로
  **주소 표를 미리 잡아 두고**(예: 64칸) 그리기가 기록될 때 CPU 가 칸을 채우는 방식 권장.
- dispatch: 계산 잡도 같은 방식(`NOT_STARTED`/`Null`).
- `vkCmdClearAttachments` 는 조건의 영향을 받는다(CTS `clear_attachments`), 렌더패스 load clear 는 아님.
  `panvk_vX_cmd_meta.c` 의 저장·복원(`#if PAN_ARCH >= 10`)을 v9 로 넓히되 이 경우를 따로 처리.
- 2차 명령 버퍼: JM 은 `vk_cmd_enqueue` 재생이라 상속이 자연히 된다 → `inheritedConditionalRendering` 도 켬.
- dEQP: `dEQP-VK.conditional_rendering.*`(1030개).
- 함정: 조건 값은 **실행 시점**에 GPU 에서 읽어야 한다(32비트, 0 아님 = 그림). 배치가 끊겨도 유지.
  GS·XFB 사슬의 계산 잡도 막아야 한다(부작용: XFB 쓰기·쿼리) — 사슬 첫 잡을 막고 뒤는 개수 0 으로.

### `xfb` — VK_EXT_transform_feedback (P0)

- 설계는 `olivia/mesa` `panvk/xfb-queries` 를 JM 으로 옮김(출처 표기). GS 가 없으면 poly **통과 GS**
  (`poly_nir_passthrough_gs`)를 VS 컴파일 때 만든다(`panvk_vX_shader.c` 1554줄 근처에 이미
  `next_stage_mask |= GEOMETRY` 가 있음).
- 새 `jm/panvk_vX_cmd_xfb.c`: `CmdBindTransformFeedbackBuffersEXT`, `CmdBegin/EndTransformFeedbackEXT`
  (계수 버퍼 읽기·쓰기는 GPU 쪽 복사 커널), `CmdDrawIndirectByteCountEXT`
  (`poly_gs_setup_indirect_byte_count`), 사슬 단계 count → prefix-sum(`poly_prefix_sum`, WLS·서브그룹 16)
  → pre(`poly_pre_gs`) 와, pre 뒤에 그리기 잡을 고치는 두 번째 보조 잡.
- 컴파일러: `nir_intrinsic_ro_to_rw_poly` 처리(olivia `ff58a09b`).
- 쿼리(F4 위): `VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT`, `VK_EXT_primitives_generated_query`.
- 노출: 확장, `transformFeedback`, `geometryStreams`(가능하면), 속성(버퍼 4, `transformFeedbackQueries`,
  `transformFeedbackDraw`), `transformFeedbackPreservesProvokingVertex = false`.
- dEQP: `dEQP-VK.transform_feedback.simple.*`(7899), `.fuzz.*`, `.primitive_restart.*`,
  `.primitives_generated_query.*`(10만 개 → `FRACTION=50`), `dEQP-VK.conditional_rendering.transform_feedback.*`.
- 함정: `rasterizerDiscard` + XFB(F1 의 깃발 사용). GS 없는 XFB 도 SW VS 가 돌아 비싸다.
  일시정지·재개. 힙 넘침. `gs` 작업과 rast 변형·사슬에서 겹침(합칠 때 `gs` 먼저).

### `gs` — geometryShader 완성과 노출 (P0)

- F3 의 기본 경로 위에: 간접 그리기(GPU 가 정하는 격자), 재시작 풀기(`panlib_unroll_restart`),
  동적 색인 모양, GS 인스턴싱(`invocations`), `gl_PrimitiveID` 입출력, GS 의 `gl_PointSize`
  (`shaderTessellationAndGeometryPointSize`), **GS 의 `gl_Layer`**: rast 변형에 JM 레이어 걸러내기
  (지금 HW VS 변형에만 적용되는 `layer_id` sysval 방식)를 적용하고, 계산 사슬은 한 번만 돌리고
  `MALLOC_VERTEX` 만 레이어마다 낸다(F2 의 "같은 명령을 모든 잡에").
- 한계값(`maxGeometry*`)은 이미 표에 있다(32/128/128/1024/1024). 멀티뷰 + GS 는 계속 미지원
  (`multiviewGeometryShader = false`, `assert` 대신 깨끗한 거절).
- 기본 노출 여부: 블롭은 `geometryShader=1`. 포크에서는 **기기 확인 전까지 driconf 로만**, 확인 뒤
  v9 기본값을 켠다(이 판단을 커밋 글에 적는다).
- dEQP: `dEQP-VK.geometry.*`(200), `dEQP-VK.draw.renderpass.shader_layer.*`,
  `dEQP-VK.multiview.*geometry*`(거절 확인), `dEQP-VK.pipeline.monolithic.no_position.*`.
- 함정: 직접 그리기의 정점 출력 버퍼가 desc 풀에서 크게 잡힘. 힙 64MB 는 안 늘어남(넘치면 조용히 틀림).
  SW VS 변형의 `allow_merging_workgroups` 단언. 계산 잡이 쓴 것을 타일러가 보는 순서 [기기].

### `tess` — tessellationShader (P1, XL)

- PanVK 전체에 처음. 참고: Honeykrisp(`hk_cmd_draw.c` 의 테셀레이션 조립, `hk_shader.c`), `src/poly`
  (`poly_nir_lower_tcs/tes`, `cl/tessellation.cl`, `cl/tessellator.h`). 출처 표기.
- 단계별 커밋: ① TCS/TES 컴파일(`panvk_vX_shader.c`), TCS·TES 의 tess 정보 합치기 ② libpan 래퍼 커널
  (새 `libpan/tessellation.cl`) ③ 새 `jm/panvk_vX_cmd_tess.c`: SW VS → TCS(패치마다 계산) → 테셀레이터
  (개수 → prefix-sum → 색인·좌표를 힙에) → TES 를 HW VS 로 색인 그리기 ④ 노출(`tessellationShader`,
  `maxTess*`, `extendedDynamicState2PatchControlPoints`, EDS3 `TessellationDomainOrigin`).
- TES → GS, tess + XFB 는 `gs`·`xfb` 가 합쳐진 뒤 다시 맞춘다. 먼저 TCS+TES → 래스터만.
- dEQP: `dEQP-VK.tessellation.*`(1114).
- 함정: 가장 큰 일. 테셀레이터 커널의 TLS·힙 사용량, `POLY_TES_PATCH_ID_STRIDE`(8192) 한계, 분수 간격.

### `raster-clip` — 클립·컬 거리, 다면 채우기 모드, 깊이 클립 점검 (P1)

- `shaderClipDistance`(`maxClipDistances 8`): 하드웨어에 사용자 클립 평면이 없다(gallium 도
  `clip_planes = 0`). VS 가 거리를 varying 으로 내고 FS 가 버리는 방식(`nir_lower_clip_fs`;
  `pan_nir_collect_varyings.c` 147~153줄에 이 경우의 처리가 이미 있음).
- `shaderCullDistance`: 도형 단위. 업스트림의 열린 MR !43156 을 먼저 가져와 읽고 그 방식을 따른다(출처).
- `fillModeNonSolid`(+ EDS3 `PolygonMode`): 삼각형을 선·점으로 바꾸는 통과 GS. `poly_passthrough_gs_key`
  에는 출력 도형 바꾸기가 없다 → 키에 다면 모드 칸을 더하거나(`src/poly/nir/poly_nir_passthrough_gs.c`,
  공용 코드라 작게) panvk 쪽에서 만든다. F3 사슬 사용.
- `depthClamp`/`depthClipEnable`/`depthClipControl` 은 이미 노출 — v9 서술자(`low/high_depth_cull`,
  DCD 깊이 범위)를 사례로 점검만.
- dEQP: `dEQP-VK.clipping.*`(308), `dEQP-VK.rasterization.{primitives,culling,polygon_as_large_points,
  primitive_size,provoking_vertex}.*`, `dEQP-VK.draw.renderpass.depth_clamp.*`,
  `dEQP-VK.pipeline.monolithic.extended_dynamic_state.*polygon_mode*`.

### `multi-viewport` — multiViewport, shaderOutputViewportIndex, shaderOutputLayer (P1)

- 하드웨어 뷰포트 배열은 쓰지 않는다. 레이어와 같은 방식: 마지막 정점 단계가 `gl_ViewportIndex` 를
  쓰고 뷰포트가 둘 이상일 때만 **뷰포트마다 그리기를 다시 내고** 셰이더가 해당 번호의 도형만 통과시킨다.
  잡마다 scissor 와 뷰포트 sysval(`viewport.scale/offset`) 사본. FS 의 `gl_ViewportIndex` 는 sysval.
- `shaderOutputLayer` 는 v9 에서 이미 동작하는 경로(VS 가 `gl_Layer` 를 쓰면 모든 레이어에 재생)라 노출만.
- 노출: `multiViewport`, `maxViewports = 16`, `shaderOutputViewportIndex`, `shaderOutputLayer`.
- dEQP: `dEQP-VK.draw.renderpass.shader_viewport_index.*`(49), `.shader_layer.*`, `.scissor.*`,
  `dEQP-VK.dynamic_state.monolithic.*`, `dEQP-VK.geometry.layered.*`(gs 와 함께).
- 함정: 잡 수 = 그리기 × 레이어 × 뷰포트. 셰이더 안에서 배열로 변환하는 방식(잡 1개)은 나중 최적화.

### `robustness2` — robustBufferAccess2 (P0)

- 먼저 `git log -S'robustBufferAccess2'` 로 v11 게이트의 이유를 찾는다. v9 에서는 UBO·SSBO **읽기도**
  `nir_lower_robust_access` 로(범위 밖 읽기 0, 쓰기 버림), `get_ssbo_size` 정확히, 정점 속성 범위 밖,
  색인 범위 밖(F2 의 자르기 + 직접 그리기는 CPU 에서).
- 검사는 기능을 켠 장치·파이프라인 강건성 상태에서만(성능).
- dEQP: `dEQP-VK.robustness.robustness2.*`(82600 → `FRACTION=20`), `.buffer_access.*`, `.index_access.*`,
  `.vertex_access.*`, `.pipeline_robustness*`.

### `queries` — 타임스탬프, 파이프라인 통계, 가림 점검 (P1)

- 타임스탬프: `CmdWriteTimestamp2` 를 `WRITE_VALUE`(`System Timestamp`)로. `timestampComputeAndGraphics`
  /`timestampPeriod` 게이트를 v9 로. **기기 커널은 UAPI 1.2 라 `gpu_can_query_timestamp` 가 거짓**
  → 커널 쪽 1.3 백포트가 들어올 때까지 기기에서는 꺼진 채다(코드는 준비, shim 에 타임스탬프 응답 추가).
- `pipelineStatisticsQuery`: IA 정점·도형, VS 호출(직접은 CPU 가 모아 커널 한 번으로, 간접은 커널),
  GS/TES 는 poly 의 `load_stat_query_address_poly`(지금 OOB) 연결, 계산 호출 수.
  FS 호출 수는 하드웨어 계수기가 없다 → 근사(문서화).
- 가림: precise·다중 레이어 점검, `inheritedQueries`.
- dEQP: `dEQP-VK.query_pool.statistics_query.*`(18775 → `FRACTION=20`), `.occlusion_query.*`,
  `dEQP-VK.pipeline.monolithic.timestamp.*`, `dEQP-VK.multiview.*queries*`.

### `formats-bc` — BC 등 형식 노출 (P1)

- shim 에 `TEXTURE_FEATURES` 를 바꾸는 환경 변수(시험 기반 커밋) → "BC 일부 없음" 경로를 shim 에서 봄.
- 지금은 BC 전부가 있어야 `textureCompressionBC`. 일부만 있을 때 형식 속성이 맞는지 확인.
- 흉내: 없는 BC 형식은 비압축 대체 형식으로 이미지를 만들고 올릴 때 해독. BC1~BC5 는 계산 커널로,
  BC6H·BC7 은 다음 단계(공개 MIT 해독기 이식 시 출처). `VK_EXT_host_image_copy` 경로는 CPU 해독
  (`src/util/format`).
- **G57(MT6789)의 `TEXTURE_FEATURES0` 값은 기록에 없다 [기기].** 다른 G57 포크 기록은 "BC1~3 은 되고
  BC4~7 은 안 됨" 이라고 하나 확인 전.
- dEQP: `dEQP-VK.texture.compressed.*`, `dEQP-VK.api.info.format_properties.*`,
  `dEQP-VK.api.copy_and_blit.*`, `dEQP-VK.image.texel_view_compatible.*`.

### `dxvk-feature-audit` — 요구 기능 대조와 표본·블렌드 점검 (P2)

- shim 의 `vulkaninfo` 를 읽어 DXVK 필수·선택·기능 수준 11_0/11_1, Zink GL 단계별, Android 15/16
  최소·기준 프로필, 블롭 값(`gpu-probe-rc8.txt`)과 대조하는 스크립트와 표.
- `sampleRateShading`·`dualSrcBlend`·`logicOp`·`independentBlend`·`occlusionQueryPrecise` 는 이미 켜짐
  → 사례로 충돌 없는지만. v10 게이트 중 v9 에서 이유 없이 꺼진 것(`shaderFloat16`,
  `samplerFilterMinmax`, `EXT_nested_command_buffer` 등)을 하나씩 판단.
- dEQP: `dEQP-VK.pipeline.monolithic.{multisample,blend,logic_op}.*`, `dEQP-VK.api.info.*`.

### `zink-bringup` — PanVK 위 Zink (P1)

- `MESON_ARGS='-Dgallium-drivers=panfrost,zink'`, `MESA_LOADER_DRIVER_OVERRIDE=zink` 로 `smoke/egl-info`.
  지금은 GL 2.1 / ES 2.0. 기능이 합쳐질 때마다 판 문자열을 기록.
- `zink_screen.c`·`docs/drivers/zink.rst` 로 GL 3.0~4.6·ES 3.0~3.2 요구표를 만들고 v9 상태를 채운다.
- shim 에서 Zink 컨텍스트로 충돌·단언을 찾는다(deqp-gles 를 `~/scratch/deqp` 에 추가 빌드, piglit 일부).
  PanVK 쪽 빈틈만 고친다.
- 합치는 순서의 맨 끝. Wayland 표시(kopper)는 `wsi` 와 함께 [기기].

### `wsi` — VK_KHR_display(mediatek KMS), Wayland (P1)

- `MESON_ARGS='-Dplatforms=wayland'`. 노출되는 인스턴스·장치 확장 확인.
- 렌더 노드와 KMS 카드가 다른 경우: KMS 가능한 기본 노드를 찾아 `wsi_device_init()` 의 `display_fd` 로
  (v3dv 의 `display_fd` 처리 참고). mediatek 쪽이 panfrost BO 의 dma-buf 가져오기를 거부하면
  스캔아웃 이미지를 KMS dumb 버퍼로 잡고 panfrost 로 가져오는 길(v3dv `device_alloc_for_wsi`, GL 의 kmsro
  와 같은 생각)을 환경 변수 뒤에 준비.
- 먼저 `kms-display-plan.md`·`kms-driver-fixes.md`·`kms-session-plan-done.md`(scratchpad)를 읽을 것.
- dEQP: `dEQP-VK.wsi.headless.*`(shim), `dEQP-VK.wsi.{display,acquire_drm_display,direct_drm,wayland}.*` 는 [기기].

### `hw-hardening` — 첫 기기 실행 대비 (P0)

`REPORT.md` 5절의 위험 목록과 위에서 찾은 결함.

1. varying 간격·점 크기: 같은 장면을 gallium(GL, surfaceless EGL) 과 PanVK 로 shim 에서 돌려
   `MALLOC_VERTEX` 의 `Allocation`·`Primitive`·`Primitive Size` 를 pandecode 로 나란히 비교하는 스크립트.
2. 레이어별 타일러 컨텍스트: `layer_offset`·FBD 내부 레이어 번호 점검, 대안 경로(타일러 컨텍스트 하나에
   `layer_count`) 를 디버그 깃발 뒤에.
3. 보조 잡 순서: 디버그 깃발 — 모든 사슬 잡에 `Suppress Prefetch`, 보조 잡 뒤 배치 끊기(느리지만 확실),
   계산과 소비 잡 사이 `CACHE_FLUSH` 잡. 기기에서 원인을 좁히는 용도.
4. 명령 버퍼 재제출: 속성 오프셋 누적 결함(F2 에서 고친 것 확인), GPU 가 고친 칸이 다시 낼 때
   올바로 되돌아가는지 전수 점검, smoke 에 "같은 명령 버퍼 세 번 제출 + 간접 인스턴스" 추가.
5. 그리기마다 다시 만드는 blend·ZSD 서술자 캐시(dirty 비트).
6. 기기 회차 준비물: 한 번에 돌리고 **기록을 남기는** 스크립트(`PANVK_DEBUG=sync,trace`, dmesg 의
   잡 fault, vulkaninfo, `TEXTURE_FEATURES`), 점검표. 기기 접근은 하지 않는다.
- dEQP: `dEQP-VK.api.command_buffers.*`, `dEQP-VK.draw.renderpass.*`(일부), `dEQP-VK.multiview.*`,
  `dEQP-VK.rasterization.primitive_size.*`.

---

## 4. 합치는 순서

기반: `jm-draw-core` → `jm-gpu-params` → `jm-poly-chain` → `jm-query-core`.

기능(덜 겹치는 것부터):

1. `wsi` — 다른 작업과 파일이 안 겹침
2. `formats-bc` — image·format·shim 만
3. `robustness2` — shader 의 강건성 구역만
4. `dxvk-feature-audit` — 기능 표 몇 줄 + 도구
5. `queries` — 쿼리 파일(`xfb` 보다 먼저)
6. `hw-hardening` — 그리기 파일의 작은 수정이라 큰 기능보다 먼저(뒤 작업이 그 위로 rebase)
7. `cond-render`
8. `mdi`
9. `multi-viewport`
10. `gs`
11. `xfb` — `gs` 뒤(rast 변형·사슬), `queries` 뒤
12. `raster-clip` — 통과 GS 를 `xfb` 와 같이 씀
13. `tess` — 사슬의 맨 앞 단계, GS·XFB 조합은 합친 뒤 맞춤
14. `zink-bringup` — 마지막에 전체 위에서 다시 측정

합칠 때마다: `build.sh`, `meson test --suite panfrost`, smoke, `dEQP-VK.draw.renderpass.*` 일부로 회귀 확인.

---

## 5. 기기에서만 알 수 있는 것(오늘 밤 주장하지 않음)

- 보조 잡이 고친 서술자를 잡 매니저가 제대로 보는지(`Suppress Prefetch`, 의존 칸 1).
- 계산 잡이 힙에 쓴 정점·색인을 뒤의 타일러 잡이 보는 순서(캐시).
- 폴리 힙(`ALLOC_ON_FAULT`)에 계산 잡이 쓸 때의 페이지 fault 처리.
- G57 의 `TEXTURE_FEATURES0`(BC), 블롭의 `tessellationShader`·`transformFeedback`·`multiDrawIndirect`·
  `multiViewport`·`pipelineStatisticsQuery` 값(기록 없음 → 첫 회차에 vulkaninfo 전체 저장).
- mediatek KMS 가 panfrost BO 를 스캔아웃으로 받는지.
- UAPI 1.3 백포트 뒤 타임스탬프.
- 모든 렌더링·계산 결과의 정확성.
