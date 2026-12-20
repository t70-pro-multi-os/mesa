## Configurations

| Label | Device | API | Device extensions |
|---|---|---|---|
| `base` | Mali-G57 MC4 | 1.3.368 | 186 |
| `base+gs` | Mali-G57 MC4 | 1.3.368 | 187 |
| `tip-uapi1.1` | Mali-G57 MC4 | 1.3.368 | 185 |
| `tip` | Mali-G57 MC4 | 1.4.368 | 189 |
| `tip+gs` | Mali-G57 MC4 | 1.4.368 | 190 |
| `v10` | Mali-G610 MC4 | 1.4.368 | 191 |

## Key items

| Item | proprietary | `base` | `base+gs` | `tip-uapi1.1` | `tip` | `tip+gs` | `v10` |
|---|---|---|---|---|---|---|---|
| `apiVersion` | 1.3.303 | 1.3.368 | 1.3.368 | 1.3.368 | 1.4.368 | 1.4.368 | 1.4.368 |
| `timestampComputeAndGraphics` | yes | yes | yes | no | yes | yes | yes |
| `geometryShader` | yes | no | yes | no | no | yes | no |
| `tessellationShader` | yes | no | no | no | no | no | no |
| `transformFeedback` | yes | no | no | no | no | no | no |
| `geometryStreams` | no | no | no | no | no | no | no |
| `multiDrawIndirect` | no | yes | yes | yes | yes | yes | yes |
| `drawIndirectCount` | no | yes | yes | yes | yes | yes | yes |
| `multiViewport` | no | no | yes | no | no | yes | no |
| `maxViewports` | 1 | 1 | 16 | 1 | 1 | 16 | 1 |
| `fillModeNonSolid` | no | no | no | no | no | no | no |
| `shaderClipDistance` | no | no | no | no | no | no | no |
| `shaderCullDistance` | no | no | no | no | no | no | no |
| `textureCompressionBC` | no | yes | yes | yes | yes | yes | yes |
| `depthClipEnable` | yes | yes | yes | yes | yes | yes | yes |
| `robustBufferAccess2` | no | yes | yes | yes | yes | yes | no |
| `robustImageAccess2` | no | no | no | no | no | no | no |
| `nullDescriptor` | yes | yes | yes | yes | yes | yes | yes |
| `shaderInt64` | yes | yes | yes | yes | yes | yes | yes |
| `shaderFloat64` | no | no | no | no | no | no | no |
| `shaderFloat16` | yes | yes | yes | yes | yes | yes | yes |
| `vertexPipelineStoresAndAtomics` | no | no | no | no | no | no | no |
| `pipelineStatisticsQuery` | no | no | no | no | no | no | no |
| `depthBounds` | no | no | no | no | no | no | no |
| `alphaToOne` | no | no | no | no | no | no | no |
| `wideLines` | yes | yes | yes | yes | yes | yes | yes |
| `largePoints` | yes | yes | yes | yes | yes | yes | yes |
| `sampleRateShading` | yes | yes | yes | yes | yes | yes | yes |
| `dualSrcBlend` | yes | yes | yes | yes | yes | yes | yes |
| `logicOp` | yes | yes | yes | yes | yes | yes | yes |
| `independentBlend` | yes | yes | yes | yes | yes | yes | yes |
| `occlusionQueryPrecise` | yes | yes | yes | yes | yes | yes | yes |
| `inheritedQueries` | no | yes | yes | yes | yes | yes | no |
| `samplerFilterMinmax` | no | no | no | no | no | no | yes |
| `shaderOutputViewportIndex` | yes | no | yes | no | no | yes | no |
| `shaderOutputLayer` | no | yes | yes | yes | yes | yes | yes |
| `conditionalRendering` | no | yes | yes | yes | yes | yes | yes |
| `primitivesGeneratedQuery` | yes | no | no | no | no | no | no |
| `protectedMemory` | yes | no | no | no | no | no | no |
| `nestedCommandBuffer` | - | no | no | yes | yes | yes | yes |
| `ycbcr2plane444Formats` | - | no | no | yes | yes | yes | yes |
| `ycbcrImageArrays` | - | no | no | yes | yes | yes | yes |
| `rasterizationOrderColorAttachmentAccess` | yes | yes | yes | yes | yes | yes | yes |
| `extendedDynamicState3ProvokingVertexMode` | yes | yes | yes | yes | yes | yes | no |
| `multisampledRenderToSingleSampled` | yes | yes | yes | yes | yes | yes | yes |
| `hostImageCopy` | yes | yes | yes | yes | yes | yes | yes |
| `deviceFault` | yes | no | no | no | no | no | no |
| `sparseBinding` | no | no | no | no | no | no | yes |
| `VK_EXT_rgba10x6_formats` | yes | no | no | no | no | no | no |
| `VK_EXT_conservative_rasterization` | no | no | no | no | no | no | no |
| `VK_EXT_fragment_density_map` | yes | no | no | no | no | no | no |
| `VK_EXT_external_memory_host` | yes | no | no | no | no | no | no |
| `VK_KHR_calibrated_timestamps` | yes | yes | yes | no | yes | yes | yes |
| `maxVertexInputAttributes` | 32 | 32 | 32 | 32 | 32 | 32 | 16 |
| `maxVertexInputBindings` | 32 | 32 | 32 | 32 | 32 | 32 | 16 |
| `maxDescriptorSetUniformBuffersDynamic` | 32 | 32 | 32 | 32 | 32 | 32 | 16 |
| `maxDescriptorSetStorageBuffersDynamic` | 32 | 32 | 32 | 32 | 32 | 32 | 8 |
| `maxComputeWorkGroupInvocations` | 384 | 256 | 256 | 256 | 256 | 256 | 1024 |
| `maxPushConstantsSize` | 256 | 256 | 256 | 256 | 256 | 256 | 256 |
| `maxClipDistances` | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `maxTessellationGenerationLevel` | 64 | 0 | 0 | 0 | 0 | 0 | 0 |
| `maxGeometryOutputVertices` | 256 | 0 | 1024 | 0 | 0 | 1024 | 0 |
| `maxTransformFeedbackBuffers` | 4 | - | - | - | - | - | - |

## DXVK

| Requirement set | `base` | `base+gs` | `tip-uapi1.1` | `tip` | `tip+gs` | `v10` |
|---|---|---|---|---|---|---|
| DXVK device creation (D3D11 up to FL 10_1, D3D9) | GAP (5) | GAP (3) | GAP (5) | GAP (5) | GAP (3) | GAP (6) |
| DXVK D3D11 FL 11_0 | GAP (6) | GAP (4) | GAP (6) | GAP (6) | GAP (4) | GAP (7) |
| DXVK D3D11 FL 11_1 | GAP (7) | GAP (5) | GAP (7) | GAP (7) | GAP (5) | GAP (8) |
| DXVK D3D11 FL 12_0 | GAP (13) | GAP (11) | GAP (13) | GAP (13) | GAP (11) | GAP (10) |
| DXVK D3D11 FL 12_1 | GAP (15) | GAP (13) | GAP (15) | GAP (15) | GAP (13) | GAP (12) |
| DXVK optional (used when present) | 31 absent | 30 absent | 32 absent | 31 absent | 30 absent | 26 absent |

Missing on `base+gs`:

- DXVK device creation (D3D11 up to FL 10_1, D3D9): `feat:fillModeNonSolid`, `feat:shaderClipDistance`, `feat:shaderCullDistance`
- DXVK D3D11 FL 11_0: the set above + `feat:tessellationShader`
- DXVK D3D11 FL 11_1: the set above + `feat:vertexPipelineStoresAndAtomics`
- DXVK D3D11 FL 12_0: the set above + `feat:sparseBinding`, `feat:sparseResidencyBuffer`, `feat:sparseResidencyImage2D`, `feat:shaderResourceResidency`, `feat:shaderResourceMinLod`, `feat:samplerFilterMinmax`
- DXVK D3D11 FL 12_1: the set above + `feat:fragmentShaderPixelInterlock`, `ext:VK_EXT_conservative_rasterization`
- DXVK optional (used when present): `feat:depthBounds`, `feat:pipelineStatisticsQuery`, `feat:shaderFloat64`, `feat:sparseBinding`, `feat:sparseResidencyBuffer`, `feat:sparseResidencyImage2D`, `feat:sparseResidencyImage3D`, `feat:sparseResidencyAliased`, `feat:shaderResourceResidency`, `feat:shaderResourceMinLod`, `feat:tessellationShader`, `feat:variableMultisampleRate`, `feat:vertexPipelineStoresAndAtomics`, `feat:samplerFilterMinmax`, `feat:leastRepresentableValueForceUnormRepresentation`, `feat:floatRepresentation`, `feat:descriptorHeap`, `feat:extendedDynamicState3SampleLocationsEnable`, `feat:fragmentShaderSampleInterlock`, `feat:fragmentShaderPixelInterlock`, `feat:smoothLines`, `feat:memoryPriority`, `feat:multiDraw`, `feat:pageableDeviceLocalMemory`, `feat:transformFeedback`, `feat:geometryStreams`, `feat:deviceFault`, `feat:maintenance11`, `ext:VK_EXT_conservative_rasterization`, `ext:VK_EXT_sample_locations`

Missing on `tip+gs`:

- DXVK device creation (D3D11 up to FL 10_1, D3D9): `feat:fillModeNonSolid`, `feat:shaderClipDistance`, `feat:shaderCullDistance`
- DXVK D3D11 FL 11_0: the set above + `feat:tessellationShader`
- DXVK D3D11 FL 11_1: the set above + `feat:vertexPipelineStoresAndAtomics`
- DXVK D3D11 FL 12_0: the set above + `feat:sparseBinding`, `feat:sparseResidencyBuffer`, `feat:sparseResidencyImage2D`, `feat:shaderResourceResidency`, `feat:shaderResourceMinLod`, `feat:samplerFilterMinmax`
- DXVK D3D11 FL 12_1: the set above + `feat:fragmentShaderPixelInterlock`, `ext:VK_EXT_conservative_rasterization`
- DXVK optional (used when present): `feat:depthBounds`, `feat:pipelineStatisticsQuery`, `feat:shaderFloat64`, `feat:sparseBinding`, `feat:sparseResidencyBuffer`, `feat:sparseResidencyImage2D`, `feat:sparseResidencyImage3D`, `feat:sparseResidencyAliased`, `feat:shaderResourceResidency`, `feat:shaderResourceMinLod`, `feat:tessellationShader`, `feat:variableMultisampleRate`, `feat:vertexPipelineStoresAndAtomics`, `feat:samplerFilterMinmax`, `feat:leastRepresentableValueForceUnormRepresentation`, `feat:floatRepresentation`, `feat:descriptorHeap`, `feat:extendedDynamicState3SampleLocationsEnable`, `feat:fragmentShaderSampleInterlock`, `feat:fragmentShaderPixelInterlock`, `feat:smoothLines`, `feat:memoryPriority`, `feat:multiDraw`, `feat:pageableDeviceLocalMemory`, `feat:transformFeedback`, `feat:geometryStreams`, `feat:deviceFault`, `feat:maintenance11`, `ext:VK_EXT_conservative_rasterization`, `ext:VK_EXT_sample_locations`

## Zink

| Requirement set | `base` | `base+gs` | `tip-uapi1.1` | `tip` | `tip+gs` | `v10` |
|---|---|---|---|---|---|---|
| Zink gl21 | GAP (3) | GAP (3) | GAP (3) | GAP (3) | GAP (3) | GAP (3) |
| Zink gl30 | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) |
| Zink gl31 | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) |
| Zink gl32 | GAP (7) | GAP (5) | GAP (7) | GAP (7) | GAP (5) | GAP (7) |
| Zink gl33 | GAP (7) | GAP (5) | GAP (8) | GAP (7) | GAP (5) | GAP (7) |
| Zink gl40 | GAP (8) | GAP (6) | GAP (9) | GAP (8) | GAP (6) | GAP (8) |
| Zink gl41 | GAP (10) | GAP (6) | GAP (11) | GAP (10) | GAP (6) | GAP (10) |
| Zink gl42 | GAP (11) | GAP (7) | GAP (12) | GAP (11) | GAP (7) | GAP (11) |
| Zink gl43 | GAP (12) | GAP (8) | GAP (13) | GAP (12) | GAP (8) | GAP (11) |
| Zink gl44 | GAP (12) | GAP (8) | GAP (13) | GAP (12) | GAP (8) | GAP (11) |
| Zink gl45 | GAP (13) | GAP (9) | GAP (14) | GAP (13) | GAP (9) | GAP (12) |
| Zink gl46 | GAP (13) | GAP (9) | GAP (14) | GAP (13) | GAP (9) | GAP (12) |
| Zink gles20 | GAP (3) | GAP (3) | GAP (3) | GAP (3) | GAP (3) | GAP (3) |
| Zink gles30 | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) |
| Zink gles31 | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) | GAP (5) |
| Zink gles32 | GAP (8) | GAP (7) | GAP (8) | GAP (8) | GAP (7) | GAP (7) |

Missing on `base+gs`:

- Zink gl21: `feat:fillModeNonSolid`, `feat:alphaToOne`, `feat:shaderClipDistance`
- Zink gl30: the set above + `ext:VK_EXT_transform_feedback`, `feat:transformFeedback`
- Zink gl31: the set above
- Zink gl32: the set above
- Zink gl33: the set above
- Zink gl40: the set above + `feat:tessellationShader`
- Zink gl41: the set above
- Zink gl42: the set above + `feat:vertexPipelineStoresAndAtomics`
- Zink gl43: the set above + `limit:maxComputeWorkGroupInvocations(256<1024)`
- Zink gl44: the set above
- Zink gl45: the set above + `feat:shaderCullDistance`
- Zink gl46: the set above
- Zink gles20: `feat:fillModeNonSolid`, `feat:alphaToOne`, `feat:shaderClipDistance`
- Zink gles30: the set above + `ext:VK_EXT_transform_feedback`, `feat:transformFeedback`
- Zink gles31: the set above
- Zink gles32: the set above + `feat:tessellationShader`, `limit:maxComputeWorkGroupInvocations(256<1024)`

Missing on `tip+gs`:

- Zink gl21: `feat:fillModeNonSolid`, `feat:alphaToOne`, `feat:shaderClipDistance`
- Zink gl30: the set above + `ext:VK_EXT_transform_feedback`, `feat:transformFeedback`
- Zink gl31: the set above
- Zink gl32: the set above
- Zink gl33: the set above
- Zink gl40: the set above + `feat:tessellationShader`
- Zink gl41: the set above
- Zink gl42: the set above + `feat:vertexPipelineStoresAndAtomics`
- Zink gl43: the set above + `limit:maxComputeWorkGroupInvocations(256<1024)`
- Zink gl44: the set above
- Zink gl45: the set above + `feat:shaderCullDistance`
- Zink gl46: the set above
- Zink gles20: `feat:fillModeNonSolid`, `feat:alphaToOne`, `feat:shaderClipDistance`
- Zink gles30: the set above + `ext:VK_EXT_transform_feedback`, `feat:transformFeedback`
- Zink gles31: the set above
- Zink gles32: the set above + `feat:tessellationShader`, `limit:maxComputeWorkGroupInvocations(256<1024)`

## Android

| Requirement set | `base` | `base+gs` | `tip-uapi1.1` | `tip` | `tip+gs` | `v10` |
|---|---|---|---|---|---|---|
| VP_ANDROID_baseline_2022 | PASS | PASS | PASS | PASS | PASS | PASS |
| VP_ANDROID_15_minimums | GAP (1) | GAP (1) | GAP (1) | GAP (1) | GAP (1) | GAP (1) |
| VP_ANDROID_16_minimums | GAP (5) | GAP (5) | GAP (6) | GAP (5) | GAP (5) | GAP (5) |

Missing on `base+gs`:

- VP_ANDROID_baseline_2022: nothing (platform: VK_KHR_surface, VK_KHR_android_surface, VK_KHR_get_physical_device_properties2, VK_EXT_swapchain_colorspace, VK_KHR_get_surface_capabilities2, VK_KHR_external_semaphore_capabilities, VK_KHR_external_memory_capabilities, VK_KHR_external_fence_capabilities, VK_ANDROID_external_memory_android_hardware_buffer)
- VP_ANDROID_15_minimums: `(ext:VK_EXT_primitives_generated_query,feat:primitivesGeneratedQuery) or (feat:pipelineStatisticsQuery)` (platform: VK_KHR_surface, VK_KHR_android_surface, VK_KHR_get_physical_device_properties2, VK_EXT_swapchain_colorspace, VK_KHR_get_surface_capabilities2, VK_KHR_external_semaphore_capabilities, VK_KHR_external_memory_capabilities, VK_KHR_external_fence_capabilities, VK_ANDROID_external_memory_android_hardware_buffer, VK_EXT_surface_maintenance1, VK_ANDROID_external_format_resolve, VK_GOOGLE_surfaceless_query)
- VP_ANDROID_16_minimums: the set above + `ext:VK_EXT_pipeline_protected_access`, `ext:VK_EXT_transform_feedback`, `feat:protectedMemory`, `feat:transformFeedback` (platform: VK_KHR_surface, VK_KHR_android_surface, VK_KHR_get_physical_device_properties2, VK_EXT_swapchain_colorspace, VK_KHR_get_surface_capabilities2, VK_KHR_external_semaphore_capabilities, VK_KHR_external_memory_capabilities, VK_KHR_external_fence_capabilities, VK_ANDROID_external_memory_android_hardware_buffer, VK_EXT_surface_maintenance1, VK_ANDROID_external_format_resolve, VK_GOOGLE_surfaceless_query)

Missing on `tip+gs`:

- VP_ANDROID_baseline_2022: nothing (platform: VK_KHR_surface, VK_KHR_android_surface, VK_KHR_get_physical_device_properties2, VK_EXT_swapchain_colorspace, VK_KHR_get_surface_capabilities2, VK_KHR_external_semaphore_capabilities, VK_KHR_external_memory_capabilities, VK_KHR_external_fence_capabilities, VK_ANDROID_external_memory_android_hardware_buffer)
- VP_ANDROID_15_minimums: `(ext:VK_EXT_primitives_generated_query,feat:primitivesGeneratedQuery) or (feat:pipelineStatisticsQuery)` (platform: VK_KHR_surface, VK_KHR_android_surface, VK_KHR_get_physical_device_properties2, VK_EXT_swapchain_colorspace, VK_KHR_get_surface_capabilities2, VK_KHR_external_semaphore_capabilities, VK_KHR_external_memory_capabilities, VK_KHR_external_fence_capabilities, VK_ANDROID_external_memory_android_hardware_buffer, VK_EXT_surface_maintenance1, VK_ANDROID_external_format_resolve, VK_GOOGLE_surfaceless_query)
- VP_ANDROID_16_minimums: the set above + `ext:VK_EXT_pipeline_protected_access`, `ext:VK_EXT_transform_feedback`, `feat:protectedMemory`, `feat:transformFeedback` (platform: VK_KHR_surface, VK_KHR_android_surface, VK_KHR_get_physical_device_properties2, VK_EXT_swapchain_colorspace, VK_KHR_get_surface_capabilities2, VK_KHR_external_semaphore_capabilities, VK_KHR_external_memory_capabilities, VK_KHR_external_fence_capabilities, VK_ANDROID_external_memory_android_hardware_buffer, VK_EXT_surface_maintenance1, VK_ANDROID_external_format_resolve, VK_GOOGLE_surfaceless_query)
