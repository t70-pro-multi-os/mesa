# dxvk-feature-audit — 작업 메모 (wave 2)

가지 `feat/dxvk-feature-audit`, worktree `wt/dxvk-feature-audit`, 기준 `feat/integration-all` (`3b3025c1e925`).
모든 시험은 panfrost drm-shim(G57, id 9093)에서 했다. shim 은 GPU 일을 실행하지 않으므로 그리기·계산
사례의 Fail 은 뜻이 없고, 여기서 본 것은 Crash·assert·API 사례 통과·pandecode 해독뿐이다.

## 1. 커밋 (기준 위 5개, 모두 lexia lim, 푸시 안 함)

| 커밋 | 제목 | 바꾼 것 |
|---|---|---|
| `bebb655b987` | panvk: advertise VK_EXT_nested_command_buffer on v9 | 확장·기능 3칸을 v9 에, `maxCommandBufferNestingLevel` 은 JM 에서 `UINT32_MAX`(CSF 는 5 그대로) |
| `70fa2f7afa0` | pan/format: add the plane formats of 12-bit YCbCr images | `X4R12_UNORM`·`X4R12X4G12_UNORM` 두 줄(10비트 평면 형식과 같은 꼴, `R16_UNORM`/`RG16_UNORM`) |
| `442ab1f16e8` | panvk: advertise the 2-plane 4:4:4 YCbCr formats and YCbCr image arrays on v9 | `VK_EXT_ycbcr_2plane_444_formats`, `VK_EXT_ycbcr_image_arrays` 와 기능 칸 |
| `a61b5336702` | panvk: advertise Vulkan 1.4 on v9 when the GPU timestamp can be queried | `get_api_version()` 이 v9 에서 `gpu_can_query_timestamp` 일 때 1.4 |
| `7c991efcce9` | docs: list the panvk extensions enabled on v9 | `docs/features.txt` 의 `VK_KHR_robustness2`·`VK_EXT_robustness2`·`VK_EXT`/`VK_ARM_rasterization_order_attachment_access` 네 줄을 `panvk/v9+` 로 |

`docs/features.txt` 의 해당 줄은 같은 커밋에서 `panvk/v9+` 로 고쳤고, `docs/relnotes/new_features.txt` 끝에 네 줄을 보탰다
(다른 가지도 같은 자리에 덧붙이므로 합칠 때 사소한 충돌이 난다).

## 2. 다른 작업자(Codex)가 남긴 것과 판정

- `panvk_vX_physical_device.c` 의 커밋 안 된 변경(중첩 명령 버퍼, YCbCr 두 확장, v9 1.4): 방향은 맞았다.
  셋으로 나눠 커밋했고 아래를 보탰다.
  - 중첩 명령 버퍼: JM 은 보조 명령 버퍼를 `vk_cmd_enqueue` 로 기록했다가 주 명령 버퍼에 재생한다.
    보조 안의 `vkCmdExecuteCommands` 도 대기열 항목 하나이고 재생 때 `vk_common_CmdExecuteCommands` 가
    다시 재생하므로 깊이 제한이 없다. 남긴 변경은 CSF 의 한계 5 를 그대로 알렸는데, JM 은 `UINT32_MAX` 로 했다.
  - `ycbcr2plane444Formats`: 규격은 이 칸이 444 2평면 형식 **네 개**를 모두 지원한다는 뜻이다. 기준 빌드는
    12비트(`G12X4_B12X4R12X4_2PLANE_444_UNORM_3PACK16`)가 미지원(형식 기능 0)이었다. 12비트 평면 형식 두 줄을
    형식 표에 넣어 네 개가 다 된다(`70fa2f7afa0`). 이 줄은 모든 세대 공용이라 v10 도 같이 얻는다.
  - 1.4: CTS `vktApiFeatureInfo.cpp` 의 1.4 한계표가 `timestampComputeAndGraphics` 최솟값 1 을 요구한다.
    그래서 타임스탬프를 읽을 수 있는 커널(panfrost 1.3 이상)에서만 1.4, 아니면 1.3. 남긴 조건 그대로 두고 이유를 주석에 적었다.
- worktree 에 있던 `VP_VULKANINFO_Mali-G57_MC4_26_99_99.json`(vulkaninfo 출력): 소스가 아니라서
  `notes/wave2/dxvk-feature-audit-files/codex-VP_VULKANINFO_Mali-G57_MC4_26_99_99.json` 로 옮겼다.
- `smoke/panvk-feature-audit.py`(공유 영역, 저장소 밖)와 `docs/panvk/dxvk-feature-audit.md`(그 출력): 스크립트의
  DXVK·Android 요구 목록이 손으로 어림한 것이어서 실제와 달랐다(예: DXVK 필수에 `multiViewport`·`shaderInt64`·
  `maintenance5/6` 가 빠져 있고 transform feedback 이 필수로 들어가 있었음, Android 16 에 중첩 명령 버퍼가 필수로
  들어가 있었음). 출력 문서도 커밋 안 된 변경이 들어간 빌드로 만든 것이라 "기준" 열이 틀렸다.
  원본 둘은 `notes/wave2/dxvk-feature-audit-files/codex-*` 로 옮기고 스크립트를 다시 썼다(3절).

## 3. 대조 도구

`smoke/panvk-feature-audit.py` (공유 영역의 작업 도구, Mesa 저장소에는 넣지 않음).

- 입력: shim 으로 돌린 `vulkaninfo --json` (`--config label:builddir[:gpu=..][:minor=N][:gs]`) 또는 파일(`--json`).
- DXVK: master 의 `src/dxvk/dxvk_device_info.cpp`(`true` 항목 = 장치 생성 필수, `false` 항목 = 선택)와
  `src/d3d11/d3d11_features.cpp` 의 `GetMaxFeatureLevel()`(11_0·11_1·12_0·12_1 조건)을 그대로 옮겼다.
  지금 DXVK 는 장치만 만들어지면 D3D11 10_1 까지 준다(그 아래 수준별 검사는 없음).
- Zink: Mesa 트리의 `src/gallium/drivers/zink/VP_ZINK_requirements.json` 을 프로필 평가기로 읽음.
- Android: KhronosGroup/Vulkan-Profiles 의 `VP_ANDROID_baseline_2022`·`VP_ANDROID_15_minimums`·
  `VP_ANDROID_16_minimums` JSON(`notes/wave2/dxvk-feature-audit-files/profiles/`). 창 시스템·인스턴스·Android
  플랫폼 확장은 "platform" 으로 따로 센다(헤드리스 리눅스 빌드에는 있을 수 없음).
- 블롭 열: `blob/notes/vulkan-caps.md` 5·6절의 값(r54p1, G57)을 표에 손으로 넣었다.
- 다시 만들기: `bash notes/wave2/dxvk-feature-audit-files/audit.sh`
  (`--config base:<integration-all build>:minor=5 … --profiles-dir … --markdown tables.md`).
  shim 은 `PAN_SHIM_DRIVER_MINOR` 5 까지만 받는다(6 은 `panfrost_query_raw` assert). 기기 커널은 1.6.

전체 출력: `notes/wave2/dxvk-feature-audit-files/tables.md`, vulkaninfo 원본: `…/vulkaninfo/vulkaninfo-*.json`.

## 4. 요구 기능 대조표

열: **기준** = `feat/integration-all`(커널 1.5 흉내), **이 가지** = 이 작업 뒤, **+gs** = `panvk_enable_gs_xfb=true`,
**블롭** = 순정 드라이버. "2차" = 이번 2차 작업 중 그 칸을 채우는 가지.

### 4.1 DXVK

| 요구 | 필요한 곳 | 블롭 | 기준 | 이 가지 | +gs | 남은 일(2차 가지) |
|---|---|---|---|---|---|---|
| Vulkan 1.3 | 장치 생성 | 1.3 | 1.3 | 1.4 | 1.4 | — |
| `geometryShader` | 장치 생성 | 예 | 아니오 | 아니오 | 예 | driconf 뒤에 있음. `xfb` 가 끝나면 기본으로 |
| `multiViewport` (`maxViewports` 16) | 장치 생성 | 아니오(1) | 아니오 | 아니오 | 예(16) | 같은 driconf 뒤 |
| `fillModeNonSolid` | 장치 생성 | 아니오 | 아니오 | 아니오 | 아니오 | `raster-clip` |
| `shaderClipDistance`, `shaderCullDistance` | 장치 생성 | 아니오 | 아니오 | 아니오 | 아니오 | `raster-clip` |
| `multiDrawIndirect` | 장치 생성, FL 11_0 | 아니오 | 예 | 예 | 예 | — |
| `textureCompressionBC` | 장치 생성 | 아니오 | 예 | 예 | 예 | 기기의 `TEXTURE_FEATURES0` 확인(shim 은 전부 켬) |
| `robustBufferAccess2`, `nullDescriptor` | 장치 생성 | 아니오/예 | 예 | 예 | 예 | — |
| `depthClipEnable`, `shaderInt64`, `shaderInt16`, `dualSrcBlend`, `sampleRateShading`, `independentBlend`, `occlusionQueryPrecise`, `depthClamp`, `depthBiasClamp`, `samplerAnisotropy`, `imageCubeArray`, `fullDrawIndexUint32`, `fragmentStoresAndAtomics`, `shaderImageGatherExtended` | 장치 생성 | 예 | 예 | 예 | 예 | — |
| 1.1~1.3 필수 칸(`descriptorIndexing`, `bufferDeviceAddress`, `timelineSemaphore`, `dynamicRendering`, `synchronization2`, `maintenance4`, `inlineUniformBlock` 등 나머지 전부) | 장치 생성 | 예 | 예 | 예 | 예 | — |
| `maintenance5`, `maintenance6`, `VK_KHR_load_store_op_none` | 장치 생성 | — | 예 | 예 | 예 | — |
| `VK_KHR_swapchain` | 장치 생성 | Android 로더 | 플랫폼 없는 빌드라 없음 | 같음 | 같음 | `wsi` 빌드(`-Dplatforms=wayland`)에서 |
| `tessellationShader` | FL 11_0 | 예 | 아니오 | 아니오 | 아니오 | `tess` |
| `drawIndirectFirstInstance` | FL 11_0 | 예 | 예 | 예 | 예 | — |
| `logicOp` | FL 11_1 | 예 | 예 | 예 | 예 | — |
| `vertexPipelineStoresAndAtomics` | FL 11_1 | 아니오 | 아니오 | 아니오 | 아니오 | 계획 없음(v13 미만은 IDVS 가 정점 셰이더를 두 번 돌림) |
| sparse 6칸, `shaderResourceResidency`, `shaderResourceMinLod`, `samplerFilterMinmax` | FL 12_0 | 아니오 | 아니오 | 아니오 | 아니오 | panfrost 커널에 VM bind 없음, v9 샘플러 서술자에 축소 방식 칸 없음 |
| `VK_EXT_conservative_rasterization`, `fragmentShaderPixelInterlock` | FL 12_1 | 아니오 | 아니오 | 아니오 | 아니오 | 하드웨어 |
| `transformFeedback` (`geometryStreams`) | 선택: D3D10+ 스트림 출력 | 예(스트림 1) | 아니오 | 아니오 | 아니오 | `xfb` |
| `pipelineStatisticsQuery` | 선택: D3D11 질의 | 아니오 | 아니오 | 아니오 | 아니오 | 프래그먼트 호출 수를 셀 잡이 없음(코드 주석) |
| `shaderFloat16`, `drawIndirectCount`, `shaderOutputLayer`, `customBorderColors`, `depthBiasControl`, `graphicsPipelineLibrary`, `nonSeamlessCubeMap`, `attachmentFeedbackLoopLayout`, `descriptorBuffer`, EDS3 5칸, `rectangularLines` | 선택 | 일부 | 예 | 예 | 예 | — |
| `shaderOutputViewportIndex` | 선택 | 예 | 아니오 | 아니오 | 예 | driconf 뒤 |
| `depthBounds`, `shaderFloat64`, `variableMultisampleRate`, `smoothLines`, `VK_EXT_sample_locations`, `multiDraw`, `deviceFault`, `memoryPriority`, `pageableDeviceLocalMemory`, `fragmentShaderSampleInterlock`, `maintenance11`, `descriptorHeap`, depth bias 표현 2칸(`leastRepresentableValueForceUnormRepresentation`, `floatRepresentation`), `extendedDynamicState3SampleLocationsEnable` | 선택 | 아니오(`deviceFault` 만 예) | 아니오 | 아니오 | 아니오 | 5절 |

요약(도구 출력): 장치 생성에 모자란 것 — 기준 5칸(`fillModeNonSolid`, `geometryShader`, `multiViewport`,
`shaderClipDistance`, `shaderCullDistance`), driconf 를 켜면 3칸. 이 가지는 DXVK 필수 칸을 바꾸지 않는다.
2차의 `raster-clip`·`xfb`(driconf 해제)가 끝나면 장치 생성 조건이 다 차고(10_1), `tess` 가 끝나면 11_0,
11_1 은 `vertexPipelineStoresAndAtomics` 가 남는다.

### 4.2 Zink (Mesa 프로필, 누적)

| 단계 | 기준 | 이 가지 | +gs | 모자란 것(+gs 기준) |
|---|---|---|---|---|
| GL 2.1 / ES 2.0 | 3 | 3 | 3 | `fillModeNonSolid`, `alphaToOne`, `shaderClipDistance` |
| GL 3.0·3.1 / ES 3.0·3.1 | 5 | 5 | 5 | + `VK_EXT_transform_feedback`(`transformFeedback`) |
| GL 3.2·3.3 | 7 | 7 | 5 | (기본 구성은 + `geometryShader`, `shaderTessellationAndGeometryPointSize`) |
| GL 4.0 | 8 | 8 | 6 | + `tessellationShader` |
| GL 4.1 | 10 | 10 | 6 | (기본 구성은 + `multiViewport`, `maxViewports` 16) |
| GL 4.2 | 11 | 11 | 7 | + `vertexPipelineStoresAndAtomics` |
| GL 4.3·4.4 / ES 3.2 | 12 | 12 | 8 | + `maxComputeWorkGroupInvocations` 1024(shim 의 스레드 수 256, 기기 값은 기기에서) |
| GL 4.5·4.6 | 13 | 13 | 9 | + `shaderCullDistance` |

2차 가지: `raster-clip`(채우기 모드·클립·컬), `xfb`, `tess`. `alphaToOne` 은 프로필에는 있으나 Zink 가 없어도
동작한다(선택 기능). 맡은 가지 없음.

### 4.3 Android (Vulkan-Profiles, GPU 쪽만)

| 프로필 | 기준 | 이 가지 | 모자란 것 |
|---|---|---|---|
| `VP_ANDROID_baseline_2022` | 통과 | 통과 | 없음 |
| `VP_ANDROID_15_minimums` | 1 | 1 | `primitivesGeneratedQuery` 또는 `pipelineStatisticsQuery` 중 하나 (`xfb` 의 질의) |
| `VP_ANDROID_16_minimums` | 5 | 5 | 위 + `VK_EXT_transform_feedback`·`transformFeedback`(`xfb`), `protectedMemory`·`VK_EXT_pipeline_protected_access`(MV-13, 커널부터) |

플랫폼 쪽으로 따로 남는 것: 표면 계열(`VK_KHR_surface`, `VK_KHR_android_surface`, `VK_EXT_swapchain_colorspace`,
`VK_KHR_get_surface_capabilities2`, `VK_EXT_surface_maintenance1`, `VK_GOOGLE_surfaceless_query`),
`VK_ANDROID_external_memory_android_hardware_buffer`, `VK_ANDROID_external_format_resolve`
(Android 빌드·Waydroid 안에서만 뜻이 있음). 인스턴스 확장 4개는 vulkaninfo 의 장치 목록에 없어서 같이 잡힌다.
커널이 타임스탬프를 못 주면(`tip-uapi1.1`) Android 16 에 `timestampComputeAndGraphics` 가 하나 더 모자란다.

### 4.4 블롭에는 있고 이 가지 뒤에도 없는 것(순정 수준 판정용)

`tessellationShader`(`tess`), `transformFeedback`·`primitivesGeneratedQuery`(`xfb`), `geometryShader` 기본 노출,
`protectedMemory`(MV-13), `VK_EXT_rgba10x6_formats`(확장 이름만, MV-11), `deviceFault`·`frameBoundary`(MV-11),
`VK_EXT_fragment_density_map`, `VK_EXT_external_memory_host`, 메모리 종류 LAZILY_ALLOCATED(MV-07),
`maxComputeWorkGroupInvocations` 384(블롭 값은 가정, 기기 값 확인).
이번에 맞춘 것: 정점 입력 32/32·동적 버퍼 32/32·`shaderFloat16`·타임스탬프는 기준에 이미 있었고, 블롭에 없는
중첩 명령 버퍼·444 2평면·YCbCr 배열·1.4 는 블롭을 넘는 쪽이다.

## 5. v10 조건으로 꺼져 있던 것의 판정

| 항목 | 판정 | 이유 |
|---|---|---|
| `shaderFloat16`, `shaderFmaFloat16` | 기준에서 이미 v9 | — |
| `VK_EXT_nested_command_buffer` | 켬 | JM 재생 구조가 그대로 중첩됨(2절) |
| `VK_EXT_ycbcr_2plane_444_formats`, `VK_EXT_ycbcr_image_arrays` | 켬 | 평면별 텍스처 + 공용 YCbCr 낮추기, 세대 무관 |
| Vulkan 1.4 | 켬(타임스탬프 조건) | 2절 |
| `samplerFilterMinmax` | 안 켬 | v9 샘플러 서술자(genxml)에 Reduction mode 칸이 없음(v10 부터 0:4). 블롭도 G57 에서는 이 확장을 안 냄. 하려면 셰이더에서 gather 로 흉내내야 함 |
| `VK_KHR_copy_memory_indirect` | 안 켬 | 구현이 CSF 명령 스트림 전용(`cs_*`). JM 은 GPU 가 크기를 고치는 도우미 잡 사슬이 필요 |
| sparse 계열, `bufferDeviceAddressCaptureReplay` | 안 켬 | panfrost 커널에 VM bind·사용자 VA 관리 없음 |
| `VK_EXT_rgba10x6_formats` (v11) | 안 켬 | 하드웨어 형식이 v11 부터. v9 는 `RGBA16_UNORM` 로 읽는 길이 있으나 형식 표·색 첨부 예외 작업 필요(MV-11) |
| `VK_KHR_cooperative_matrix`, `VK_EXT_conservative_rasterization` (v11) | 안 켬 | 블롭도 G57 에서 없음, 요구하는 사용처 없음 |
| `ANDROID_external_format_resolve` | 안 봄 | Android 빌드 전용 |

## 6. 돌린 것과 결과

기준 빌드는 `wt/integration-all/build`, 이 가지는 `build/dxvk-feature-audit`. 목록은 `notes/wave2/dxvk-feature-audit-files/lists.sh <폴더>` 가
mustpass 1.4.7.1 에서 뽑는다, 실행은 `run-shim.sh <build> <목록>`, `PAN_SHIM_DRIVER_MINOR=5`(1.4 가 켜지는 구성).

| 목록 | 내용 | 기준 | 이 가지 | 바뀐 것 |
|---|---|---|---|---|
| `plan.txt` 6355건 | `pipeline.monolithic.multisample`·`blend` 4건마다 1, `logic_op` 전부, `query_pool.occlusion` 2건마다 1, dual source 40건마다 1 | Pass 21, Fail 4105, Skip 2193, Crash 36 | 같음 | 0건. Crash 36 은 모두 `shim:query-never-available` |
| `expose.txt` 16460건 | 중첩 명령 버퍼 사례 전부(68), `api.command_buffers` 전부, `api.info`·`info` 전부, secondary 사례 25건마다 1, `ycbcr.*2plane_444` 8건마다 1, `ycbcr.*array` 3건마다 1 | Pass 10180, Fail 1581, Skip 4699, Crash 0 | Pass 10187, Fail 1722, Skip 4551, Crash 0 | 153건: Skip→Pass 10, Skip→Fail 138, Pass→Fail 4, Fail→Pass 1 |
| `info.txt` 10513건 (`api.info`·`info`·`api.version_check`, 커널 1.1 흉내 = 1.3) | | Pass 10123, Skip 390 | 같음 | 0건 |
| `y12.txt` 4000건 (`ycbcr.*12x4` 6건마다 1) | | Skip 4000 | Pass 1, Fail 1834, Skip 2165 | Skip→Fail 1834, Skip→Pass 1, Crash 0 |

- Skip→Pass 10: `api.command_buffers.nested_execute`, `nested_execute_multiple_levels`, `api.info.vulkan1p4.*` 5,
  `vulkan1p4_limits_validation.general`, `create_device_with_promoted14_structures`, `subgroup_features.flags`.
- Skip→Fail: 새로 켜진 기능의 그리기·계산 사례(shim 에서는 결과가 0 이라 Fail). `record_simul_use_nested` 류는
  중첩 아닌 기존 `record_simul_use_secondary_*` 와 같은 이유(계산 결과)로 Fail.
- Pass→Fail 4, Fail→Pass 1 (`renderpasses.dynamic_rendering.{complete,partial}_secondary_cmd_buff.*`):
  shim 의 되읽기 값이 같은 프로세스의 앞 사례에 따라 달라져서 생긴 뒤바뀜이다. 다섯을 하나씩 따로 돌리면 두 빌드가
  같은 결과를 낸다(넷은 두 빌드 모두 Pass, `…depth_max_stencil_min_testing_depth` 는 두 빌드 모두 Fail).
  묶음 안에서의 실패 글은 "Image comparison failed … (0, 0, 128, 191)" 처럼 0 이 아닌 값을 읽은 것. 드라이버 변화 아님.
- pandecode(`run-shim.sh --trace`, 이 가지): 중첩 명령 버퍼 사례
  (`renderpasses.renderpass2.nested_command_buffers.ext.secondary_inline.inline_secondary`: Malloc vertex 7,
  Compute 2, Fragment 1, Write value 2), `ycbcr.format.g8_b8r8_2plane_444_unorm.compute_linear_array` 와
  `…g12x4_b12x4r12x4_2plane_444_unorm_3pack16.compute_linear_array`(Compute 13) 모두 "pandecode-check: clean".
  이 작업은 새 잡 종류를 만들지 않는다(재생된 명령이 기존 잡 사슬을 그대로 냄).
- 표본·블렌드 사례의 추적(기준과 이 가지 둘 다): `multisample.min_sample_shading.min_0_0.samples_4.primitive_line`
  은 clean. 블렌드 셰이더를 쓰는 사례(`blend.dual_source.format.a1r5g5b5_unorm_pack16…`, `logic_op.r8g8b8a8_uint.and`,
  `blend.format.r8g8b8a8_unorm…`)는 pandecode-check 가 Blend 서술자의 `A: XXX: INVALID`, `C: XXX: INVALID`,
  `Format (v7): … BAD BIT` 를 "기준과 비교할 것" 으로 낸다. 기준 빌드와 줄 수까지 같다. 원인: 블렌드 셰이더 방식일 때
  `panvk_vX_blend.c` 가 equation 워드를 0 으로 두는데(모든 세대 공용 코드, 갈륨은 SRC/SRC/ZERO 를 채움) pandecode 는
  방식과 무관하게 equation 과 고정 기능 쪽 칸을 다 풀어 적는다. 하드웨어가 셰이더 방식에서 equation 을 읽지 않는다는
  가정 위의 기존 동작이고 이 작업에서 바꾸지 않았다. `pandecode-check.sh` 의 "알려진 것" 목록에 넣을 후보.
- 빌드: `build.sh` 경고 0. `test.sh` 12/12. `smoke.sh` ALL OK(v7·v10 포함). `smoke-gl.sh` ALL OK
  (`pan_format.c` 가 GL 과 공용).

### 기준 목록 `caselists/baseline.txt` (19 953건, 기본 환경 = 커널 1.1 흉내)

| | Pass | Fail | Skip | Crash | Timeout | Crash 종류 |
|---|---|---|---|---|---|---|
| 기준(`wt/integration-all/build`, 같은 날 다시 돌림) | 1047 | 7362 | 11422 | 121 | 1 | query-never-available 87, device-lost 18, no-dmabuf-export 6, unparsed-result 10 |
| 이 가지 | 1089 | 7910 | 10829 | 124 | 1 | query-never-available 86, device-lost 22, no-dmabuf-export 6, unparsed-result 10 |

- `DRIVER:*` 종류는 두 쪽 모두 0. Timeout 1건(`spirv_assembly.constant_data.specialization.count_and_data.width_1_decl_127_actual_262128_comp`)은
  두 쪽 공통이고 처음 기준선(`baseline/results.csv`)에도 Timeout.
- 바뀐 453건 중 Skip→Fail 389·Skip→Pass 38 은 새로 도는 사례다: `conditional_rendering.*` 408(CTS 가 이 묶음의
  draw_indirect·clear_attachments·dispatch 사례에 `VK_EXT_nested_command_buffer` 를 요구함. 기준에서는
  "VK_EXT_nested_command_buffer is not supported" 로 건너뜀), `multiview.*nested_cmd_buffer` 12,
  `api.command_buffers.*nested*` 5, 12비트 평면 형식의 `api.copy_and_blit` 2.
- 나빠진 쪽 12건(Pass→Fail 8, Pass→Crash 2, Fail→Crash 2)과 좋아진 쪽 14건(Fail→Pass 13, Crash→Pass 1)은
  질의·되읽기 사례의 뒤바뀜이다(`multiview.*queries*` 9, `glsl.texture_functions` 2, `api.image_clearing` 1; 반대쪽은
  `fragment_operations.occlusion_query` 10 등). 나빠진 12건을 하나씩 따로 돌리면 두 빌드가 같은 결과를 낸다
  (3건 Pass, 질의 9건은 "occlusion, result: 0" Fail). 묶음 안에서는 앞 사례의 `shim:query-never-available`
  → `shim:device-lost` 가 순서에 따라 번진다(README 의 표와 같은 현상).
- `run-shim.sh` 는 처음 기준선(f68fa3c)과 견주므로 이 가지에서 종료값 1("new crashes" 12건, 모두 위 shim 종류)이다.
  기준 빌드도 같은 종류로 1 이다.


## 7. 기기에서만 확인되는 것

- 중첩 명령 버퍼 사례의 그리기 결과(`dEQP-VK.*nested_c*`, `api.command_buffers.*nested*`).
- 444 2평면 4종과 12비트 평면 형식의 샘플링·복사 값(`dEQP-VK.ycbcr.*2plane_444*`, `*12x4*`).
  10·12비트 평면은 16비트 정규화 형식으로 읽으므로 값은 `v << (16 - bits)` 를 65535 로 나눈 것이다
  (10비트 평면이 이미 쓰는 방식, 최대 오차 1 LSB 미만).
- 1.4: 기기 커널(1.6)에서 `apiVersion` 1.4, `dEQP-VK.api.info.vulkan1p4*`·`dEQP-VK.info.device_mandatory_features`.
- `textureCompressionBC`(하드웨어 비트), `maxComputeWorkGroupInvocations` 실제 값.

## 8. 남겨 둔 것

- `runs/dxvk-v9-feature-audit-1204-211123`(다른 작업자가 돌린 `api.info.vulkan1p4*` 6건, 모두 Pass)은 지우지 않았다.
- 내 실행 출력(`runs/dxvk-feature-audit-*`, `runs/smoke*-dxvk-feature-audit-*`)과 `~/scratch/dxvk-audit` 는 지웠다.

## 9. 하지 않은 것

- `alphaToOne`(Zink 프로필 항목): 프래그먼트 셰이더 변형과 EDS3 동적 상태가 필요.
- `samplerFilterMinmax` 흉내, JM 용 `VK_KHR_copy_memory_indirect`, `VK_EXT_rgba10x6_formats`, `VK_EXT_multi_draw`,
  `VK_EXT_device_fault`: 5절·4.1 의 이유. 요구 표에서 필수가 아니라 선택이다.
- 이 가지로는 DXVK 필수 칸이 늘지 않는다. 필수 5칸은 `raster-clip`, `xfb`(driconf 해제)의 일이다.

## 10. 검토 지적 반영 (가지 끝 `7c991efcce9`, 이전 끝 `74a6c8da25f`)

코드는 이전 끝과 한 글자도 다르지 않다(`git diff 74a6c8da25f 7c991efcce9` 는 `docs/` 두 파일뿐). 바꾼 것은 커밋 메시지 둘과 문서다.

- 지적 1(`VK_EXT_ycbcr_image_arrays` 메시지): 맞다. `panvk_image_use_yuv_tex()` 의 일곱 형식은 v9 에서 YUV 텍스처 하나로 샘플링하고,
  `pan_texture_get_array_size()` 가 배열 크기를 두 배로 해서 층 L 의 평면 서술자가 2L, 2L+1 에 놓인다. v9 텍스처 장치가 이 순서로
  고르는지는 어디에도 적혀 있지 않으므로 메시지에 가정으로 적었다(`442ab1f16e8`). 코드는 그대로.
  기기에서 먼저 볼 것: `dEQP-VK.ycbcr.format.{g8_b8r8_2plane_420_unorm,g10x6_b10x6r10x6_2plane_420_unorm_3pack16,g8b8g8r8_422_unorm,g8_b8_r8_3plane_420_unorm}.*array*`.
  0번 위 층이 틀린 값을 읽으면 기능을 내리지 말고 `panvk_image_use_yuv_tex()` 가 v9 에서 `arrayLayers > 1` 인 이미지에 false 를
  돌려주게 한다(평면마다 텍스처).
- 지적 2(`pan/format` 메시지): 맞다. `VTR_IB` 때문에 `VK_FORMAT_R12X4_UNORM_PACK16`, `VK_FORMAT_R12X4G12X4_UNORM_2PACK16` 이 모든 세대에서
  그 자체로 샘플링·색 첨부(블렌드)·저장·정점·텍셀 버퍼 형식이 되고, 12비트 3평면 420/422/444 도 지원된다. 메시지에 그 범위와
  아래 4비트가 16비트 값의 일부로 읽히고 쓰인다는 점을 적었고, `docs/relnotes/new_features.txt` 에 "12-bit YCbCr formats on panvk" 한 줄을
  같은 커밋에 넣었다(`70fa2f7afa0`).
- 지적 3(`docs/features.txt`): 1.4 줄은 그대로 둔다(커널 조건을 적는 표기가 없고, 조건은 커밋 메시지에 있다). 기준 가지에서 온 낡은 네 줄은
  `panvk_vX_physical_device.c` 가 `PAN_ARCH >= 9` 로 켜는 것을 확인하고 작은 커밋 하나로 고쳤다(`7c991efcce9`).

다시 돌린 것(끝 `7c991efcce9`):

- `build.sh` → "build.sh: ninja exit 0, 0 distinct warning line(s) in this run"
- `test.sh` → "Ok: 12  Fail: 0"
- `smoke.sh` → "smoke.sh: ALL OK", `smoke-gl.sh` → "smoke-gl.sh: ALL OK"
- `plan.txt` 6355건(`PAN_SHIM_DRIVER_MINOR=5`), 기준과 이 가지: 둘 다 Pass 21, Fail 4105, Skip 2193, Crash 36, 사례별 상태 차이 0건.
  Crash 36 은 모두 `shim:query-never-available`. `run-shim.sh` 종료값 0, 처음 기준선에 없는 Crash·Timeout 0건.
- 가운데 커밋들은 따로 빌드하지 않았다. 고쳐 쓰기 전 같은 코드의 커밋들과 차이가 문서뿐이다.

정리: `runs/dxvk-feature-audit-fix-plan*`, `runs/smoke*-dxvk-feature-audit-1204-234128`, `~/scratch/dxvk-fix` 삭제.
