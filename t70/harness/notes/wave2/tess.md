# tess — tessellationShader (PanVK v9/JM) 작업 메모

가지 `feat/tess`, worktree `/home/builder/src/wt/mesa-feat/wt/tess`, 기준 `feat/integration-all`(`3b3025c1e925`).
검토에서 나온 문제를 고친 뒤의 상태다. 끝 커밋 `afaf54a9f60`(고치기 전 끝은 `23b5c4551a4`).

## 커밋 (아래에서 위로 쌓임)

1. `d9be9a6a19b pan/clc: don't split struct variables before OpenCL memory is lowered` — 그대로.
2. `9d7b157690c panvk: dirty the push uniforms of every stage push constants are for` — 그대로(앞 작업자의 변경).
3. `6875445020d poly: let a tessellated draw start from any patch` — **새로**. `poly_tess_params::first_patch`,
   `POLY_TES_MAX_PATCHES_PER_DRAW`(524288). asahi 는 0 으로 두므로 동작이 같다(asahi 는 이 빌드 구성에 없어서
   컴파일해 보지 못했다 — 구조체 초기화가 이름 지정 방식이라 문제없을 것으로 봤다).
4. `272b3a702fd panvk: compile tessellation shaders on v9` — TES 계산 변형(`PANVK_TES_VARIANT_SW`) 추가,
   `gl_PrimitiveID` 출력은 FS 가 읽을 때만, GS 에 `prev_stage = TESS_EVAL` 알림.
5. `5ec0e3cd4b9 pan/libpan: add tessellation kernels` — 커널을 다시 썼다(아래).
6. `5333f7d3416 panvk/jm: let a generated draw be emitted several times` — **새로**. `jm_draw_emit()` 의 단언 완화.
7. `fc1d13f43cc panvk/jm: let other chains run the geometry shader stages` — **새로**. GS 사슬 조각을 밖에서 쓰게
   내놓기만 한다(동작 변화 없음).
8. `a58a4cb7b2c panvk/jm: tessellate draws with the poly chain` — TES → GS, 그리기 나누기, 힙 처리 포함.
9. `afaf54a9f60 panvk: advertise tessellationShader on v9 behind panvk_enable_gs_xfb` — 주석·커밋 글만 바뀜.

## 검토 지적별 처리

- **(major) TES → GS 가 조용히 버려짐** → 구현했다. TES 계산 변형 + 생성된 그리기마다 GS 단계
  (`panlib_tess_gs_setup_jm` → SW TES → [통계] → GS main → 그리기). 정점 매개변수는 둘
  (VS/TCS 용, TES/GS 용)이고 `poly.vertex_params` sysval 을 테셀레이터 뒤에서 바꾼다. 감김 방향은 GS 가 있을 때
  `poly_tess_params::ccw` 로 TES 가 정점을 바꾸고 래스터라이저 뒤집기는 끈다(Honeykrisp 와 같음).
  GS 의 `gl_PrimitiveIDIn` 은 패치 번호(poly 의 `load_tes_primitive_id`) — Honeykrisp 는 `prev_stage` 를 아무도
  설정하지 않아 이 경로가 죽어 있었다. PanVK 는 파이프라인의 단계를 한 번에 컴파일하므로
  `compile_shaders()` 에서 설정한다.
- **(major) 패치 × 인스턴스 > 524288 이면 색인이 넘침** → 그리기를 나눈다. 검토가 권한 "CPU 에서 인스턴스
  범위로 사슬을 여러 번" 대신, **테셀레이션은 한 번에 하고 래스터 그리기만 나눈다**: 색인(패치 × 8192 + 정점)은
  2^32 에서 저절로 넘치므로 524288 패치씩 끊으면 조각 안에서는 색인이 겹치지 않는다. 조각마다
  `first_patch` 가 든 매개변수 사본(접두합 커널이 복사)과 `out_draws` 한 칸. 직접 그리기는 조각 수를 CPU 가 알고,
  간접 그리기는 "힙에 들어갈 수 있는 패치 수"로 정한다(보통 1, 출력이 아주 작은 셰이더는 2 이상 — 남는 조각은
  Null 잡. CTS 의 간접 사례는 2).
- **(major) 힙 한계를 그리기 수로 셈** → 검토가 권한 "최악값 × 패치 수를 배치에 누적해서 넘으면 배치 나누기"는
  **따르지 않았다**. 최악값(사각 패치 수준 64 = 132 KiB)으로 세면 패치 990개마다 배치를 끊게 되는데, 수준 4 짜리
  패치 5000개 그리기 하나(실제 3 MiB)에도 배치가 끊겨 타일 전체 저장·되읽기가 생긴다. 블롭 동급 성능 규칙에
  어긋난다. 대신:
  - tess 그리기마다 **힙을 비우고 시작**한다. 비우는 `WRITE_VALUE` 잡은 d1 = 배치의 마지막 타일러 잡,
    d2 = 앞 사슬의 마지막 잡. 한계가 "배치당 128 MiB"에서 "그리기당 128 MiB"가 된다(대략 삼각형 800만 개).
    가정: `MALLOC_VERTEX` 잡이 끝나면 색인·정점 자료를 더 읽지 않는다. **기기 확인 필요.**
  - tess 뒤에 힙을 쓰는 사슬(GS 간접, robust2)도 같은 방식으로 비우고 시작한다(`batch->poly.heap_tess`,
    `heap_ready = false`, `poly.last_job` = 마지막 타일러 잡).
  - 넘침은 치명적이지 않다: 접두합 커널이 색인 총합으로 2차 패스의 사용량 상한을 계산해(패치의 점 수 ≤ 색인 수)
    안 들어가면 빈 그리기를 쓰고 `index_buffer = NULL` → 2차 패스는 아무것도 안 한다. 간접 setup,
    tess-GS setup 도 64비트로 계산해 먼저 확인한다. `abort()` 로 가는 길은 tess 사슬에 없다.
- **(minor) 간접 경로의 32비트 크기 계산** → 위와 같이 64비트 + 확인. 접두합은 포화 덧셈.
- **(minor) TES 가 항상 `gl_PrimitiveID` 를 씀** → 같이 컴파일되는 FS 가 읽을 때만(FS 없이 컴파일되면 쓴다).
- **(minor) 저작권 표기** → `tessellation.cl` 머리말에 libagx 출처와 "Copyright 2023 Alyssa Rosenzweig".
- **(minor) `num_workgroups` 0** → `assert(!gpu_wg_count || !shader->info.cs.precomp_num_workgroups_mask)`.

## 설계에서 알아둘 것

- 사슬(직접): 힙 비우기 → SW VS → TCS → 세기 → 접두합 → 테셀레이트 → 조각마다 [helper(SP) + MALLOC_VERTEX].
  간접: … → setup(SP) → VS/TCS/세기/접두합/테셀레이트 → 조각마다 그리기.
  GS 가 있으면 조각마다: GS setup(SP) → SW TES(SP) → [통계] → GS main → helper(SP) → MALLOC_VERTEX.
- GS 단계는 직접 그리기여도 항상 GPU 가 크기를 정한다(입력 = `out_draws`).
- 조각 수 상한(`tess_max_draws`): 잡 색인 예산의 일부를 조각당 잡 수로 나눈 값. 직접 그리기가 이를 넘으면
  `VK_ERROR_OUT_OF_DEVICE_MEMORY`(패치 수억 개 수준).
- TCS 의 barrier 는 워크그룹 범위. 접두합 커널은 서브그룹 연산 없이 로컬 메모리 + barrier 2개.
- 공용 파일에서 겹칠 곳: `jm/panvk_vX_cmd_draw_poly.c`(`poly_prepare_params` 를 둘로 나눔, `poly_stage_heap_init`
  앞머리, 끝의 `jm_tess_stage_draws` 호출, 내보내는 함수 3개), `jm/panvk_cmd_poly.h`, `panvk_vX_shader.c`
  (`panvk_compile_shader` 인자 `linked_fs` 추가), `jm/panvk_vX_cmd_draw_valhall.c`(`jm_draw_emit` 한 군데).

## 안 한 것 / 한계

- tess + XFB: `xfb` 가 합쳐진 뒤.
- 파이프라인 통계(TCS 패치 수, TES 호출 수): 안 셈. `pipelineStatisticsQuery` 는 광고되지 않는다.
- 그리기 하나가 힙(128 MiB)에 안 들어가면 그 그리기는 그려지지 않는다(크래시는 없음). 힙을 키우려면
  panfrost 의 32비트 주소 공간 안에서 정해야 한다.
- `multiviewTessellationShader` false. 블롭의 화면 밖 패치 버리기(`bbox_test_enabled`) 없음.
- 조건부 렌더링 + tess: CTS 에 사례가 없어 코드 검토만.
- 조각이 2개 이상인 길(패치 524288 초과)은 CTS 에 사례가 없다. 임시로 조각 수를 2개 늘려서(커밋하지 않은 환경
  변수 훅) 추적만 확인했다.
- 기본 노출: `panvk_enable_gs_xfb` 뒤 그대로(GS 와 같은 사슬을 쓰고, 기기 확인 전).

## 시험 (shim, GPU 9093)

끝 커밋의 트리에서(커밋 재구성 전후로 트리가 같음을 `cmp` 로 확인):

- `build.sh`: `ninja exit 0, 0 distinct warning line(s)`. 커밋별 빌드는 아래.
- `test.sh`: `Ok: 12`, `Fail: 0`. `smoke.sh`: `smoke.sh: ALL OK`. `smoke-gl.sh`: `smoke-gl.sh: ALL OK`.
- `panvk_enable_gs_xfb=true run-shim.sh build/tess 'dEQP-VK.tessellation.*'`(1114): Pass 33 / Fail 501 / Skip 580,
  Crash 0, Timeout 0, worse 0, new crashes 0. 기준 빌드는 Skip 1114. (고치기 전 Pass 44 / Fail 490 과의 차이는
  `misc_draw.switch_*` 류 — 두 그림을 비교하는 사례라 shim 에서는 남은 메모리에 따라 오락가락한다. GS 가 든 사례는
  이제 사슬을 실제로 탄다.)
- 같은 옵션, `dEQP-VK.geometry.*,dEQP-VK.draw.renderpass.shader_layer.*,dEQP-VK.pipeline.monolithic.no_position.*`(518):
  내 빌드 Fail 272 / Skip 246, 기준 빌드 Fail 214 / Skip 304, 둘 다 Crash 0. 차이는 Skip → Fail 58건뿐.
- `run-shim.sh build/tess caselists/baseline.txt`(19953)와 같은 목록을 기준 빌드(`wt/integration-all/build`)로:
  둘 다 Pass 1047 / Fail 7361 / Skip 11422 / Crash 121 / Timeout 2, 사례별 상태 차이 0건. 크래시 분류는 둘 다
  `shim:query-never-available` 87, `shim:device-lost` 18, `runner:unparsed-result` 10, `shim:no-dmabuf-export` 6,
  `timeout` 2, `DRIVER:*` 0. (스크립트가 말하는 "worse 36 / new 14" 는 옛 `panvk-v9` 기준선과의 비교이고 기준 빌드도 같다.)
- pandecode(`run-shim.sh --trace`, `panvk_enable_gs_xfb=true`), 모두 `pandecode-check: clean`:
  - `misc_draw.fill_cover_quads_equal_spacing_draw`: Compute 24, Malloc vertex 3, Write value 7, SP 3.
  - `…_draw_indirect`: Compute 33, Malloc vertex 6, SP 21(조각 2개).
  - `geometry_interaction.passthrough.tessellate_triangles_passthrough_geometry_no_change`: Compute 19, MV 2, SP 4.
    GS 사슬 하나: WV(힙) → VS → TCS → 세기 → 접두합 → 테셀레이트 → GS setup(SP) → TES(SP, d1=setup) →
    GS main(d1=setup) → helper(SP, d1=GS main) → MALLOC_VERTEX(d1=helper).
  - `geometry_interaction.scatter.geometry_scatter_layers`: Compute 10, MV 8, SP 10.
  - `geometry_interaction.limits.output_required_max_geometry`: Compute 11, MV 1, SP 3.
  - 조각 수 +2 훅을 켠 채 위 네 사례: 모두 clean(직접 MV 9, 간접 MV 12, GS MV 6 / 24).
    같은 훅 + `PANVK_DEBUG=jm_flush` 로 `geometry_interaction.*,misc_draw.*`(127): Crash 0.

shim 은 아무것도 실행하지 않으므로 Fail 은 뜻이 없다.

## 기기에서만 확인되는 것

- 힙을 그리기마다 비우는 가정: 앞 그리기의 `MALLOC_VERTEX` 가 끝난 뒤에는 힙의 색인·좌표를 아무도 읽지 않는다.
  틀리면 tess 그리기가 연달아 있을 때 앞 그리기가 깨진다.
- 계산 잡(VS·TCS·TES·테셀레이터)이 쓴 것을 뒤 잡과 타일러가 보는 순서, 힙(ALLOC_ON_FAULT) 페이지 폴트.
- 성긴 정점 번호(패치 × 8192 + 정점)로 색인 그리기를 해도 MALLOC_VERTEX 가 정점 범위만큼 메모리를 잡지 않는다는 가정.
- TES 가 쓴 `gl_PrimitiveID` 가 FS 로 넘어가는지, FS 가 안 읽을 때 빼도 되는지(`Primitive Index Override`).
- GS 의 `gl_PrimitiveIDIn` = 패치 번호(`dEQP-VK.tessellation.geometry_interaction.*`, `primitive_id` 류).
- 앞면 판정(`winding.*`, `misc_draw.switch_domain_origin_*`), GS 가 있을 때의 정점 바꾸기(`*_with_geom_shader`).
- 워크그룹 barrier 가 든 TCS(출력 패치 > 16), 접두합 커널의 barrier 2개.
- 분수 간격·불변성: 테셀레이터 커널의 계산 결과.
- 힙에 안 들어가는 그리기가 실제로 조용히 빠지는지(커널이 쓴 빈 그리기 → Null 잡), 실제로 몇 패치까지 되는지.
- 성능: 간접 tess 그리기의 남는 조각(Null 잡 + helper 하나)의 비용, 패치당 워크그룹 1×1×1 인 테셀레이터 커널,
  블롭과의 프레임 시간 비교.
- 조건부 렌더링 + tess, EDS2 patch control points·EDS3 domain origin 을 그리기 사이에 바꾸기.
- 전체 `dEQP-VK.tessellation.*`(1114) 통과 여부, kbase 기록 6번(`tess`)과 대조.

## 앞 작업자가 남긴 것의 처리 (이전과 같음)

- 커밋 `8904b216fec`("poly: support non-32 subgroup sizes…", 작성자 "t70 port"): 가지에서 뺌. 패치 보관:
  `notes/wave2/tess-other-engineer/0001-poly-support-non-32-subgroup-sizes-in-poly_work_grou.patch`.
- 미커밋 변경(`notes/wave2/tess-other-engineer/uncommitted-panvk.diff`): push constant 은 그대로, `panvk_cmd_draw.h`·
  `panvk_vX_cmd_draw.c` 는 채택, `panvk_shader.h` 는 고쳐서 채택. 그가 넣었다가 내가 뺐던 `PANVK_TES_VARIANT_SW` 는
  이번에 구현과 함께 다시 들어갔다.
