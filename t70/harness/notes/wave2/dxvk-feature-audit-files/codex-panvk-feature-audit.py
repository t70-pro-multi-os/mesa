#!/usr/bin/env python3
"""
PanVK v9 (Mali-G57 Valhall JM) Vulkan capability audit tool.

Reads a Khronos Vulkan Profiles JSON exported by `vulkaninfo --json` (or runs
`vulkaninfo --json` on a Mesa build through the harness's shim-env.sh) and checks
it against:
  - DXVK 2.x mandatory, D3D11 FL 11_0 / FL 11_1, and optional requirements
  - Zink OpenGL 2.1..4.6, GL 4.6 Optimal, and OpenGL ES 2.0..3.2 requirements
    (parsed directly from Mesa src/gallium/drivers/zink/VP_ZINK_requirements.json)
  - Android 15 (Vulkan 1.3 / Android Baseline 2022) and Android 16 (Vulkan 1.4)
    device-capability profiles (with headless-Linux WSI/gralloc items noted
    separately so GPU-side gaps are unmistakable)
"""

import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

# The harness (shim-env.sh) is three directories up; the Zink profile comes
# from the Mesa tree (MESA_SRC, default ~/src/mesa).
ROOT = Path(__file__).resolve().parents[3]
DEFAULT_ZINK_JSON = (Path(os.environ.get("MESA_SRC", Path.home() / "src" / "mesa"))
                     / "src/gallium/drivers/zink/VP_ZINK_requirements.json")

# Limits where a LOWER device value is better (maximum allowed value).
MAX_TYPE_LIMITS = {
    "minMemoryMapAlignment",
    "minTexelBufferOffsetAlignment",
    "minUniformBufferOffsetAlignment",
    "minStorageBufferOffsetAlignment",
    "minTexelOffset",
    "minTexelGatherOffset",
    "minInterpolationOffset",
    "bufferImageGranularity",
    "nonCoherentAtomSize",
    "optimalBufferCopyOffsetAlignment",
    "optimalBufferCopyRowPitchAlignment",
    "robustStorageBufferAccessSizeAlignment",
    "robustUniformBufferAccessSizeAlignment",
    "storageTexelBufferOffsetAlignmentBytes",
    "uniformTexelBufferOffsetAlignmentBytes",
    "descriptorBufferOffsetAlignment",
    "minPlacedMemoryMapAlignment",
}


def parse_api_version(ver_str: str) -> tuple[int, int, int]:
    parts = ver_str.split(".")
    return (int(parts[0]), int(parts[1]), int(parts[2]) if len(parts) > 2 else 0)


def run_vulkaninfo_json(build_dir: str, gpu_id: str, driver_minor: int | None,
                        enable_gs_xfb: bool) -> dict:
    with tempfile.TemporaryDirectory(prefix="panvk-audit-") as tmpdir:
        out_json = os.path.join(tmpdir, "vkinfo.json")
        env_bits = [f"PAN_GPU_ID={gpu_id}"]
        if driver_minor is not None:
            env_bits.append(f"PAN_SHIM_DRIVER_MINOR={driver_minor}")
        if enable_gs_xfb:
            env_bits.append("panvk_enable_gs_xfb=true")
        env_prefix = " ".join(env_bits)
        cmd = (
            f'. "{ROOT}/shim-env.sh" "{build_dir}" && '
            f'{env_prefix} shim vulkaninfo --json -o "{out_json}" >/dev/null 2>&1'
        )
        res = subprocess.run(["bash", "-c", cmd], check=False)
        if res.returncode != 0 or not os.path.exists(out_json):
            raise RuntimeError(
                f"vulkaninfo --json failed for build={build_dir} gpu={gpu_id} "
                f"(rc={res.returncode})"
            )
        with open(out_json, "r", encoding="utf-8") as f:
            return json.load(f)


class DeviceCaps:
    def __init__(self, vkinfo_json: dict):
        self.raw = vkinfo_json
        profile = next(iter(vkinfo_json["profiles"].values()))
        self.api_version_str = profile["api-version"]
        self.api_version = parse_api_version(self.api_version_str)
        self.label = profile.get("label", "unknown")

        cap = next(iter(vkinfo_json["capabilities"].values()))
        self.extensions: dict[str, int] = cap.get("extensions", {})
        self.features_by_struct: dict[str, dict] = cap.get("features", {})
        self.props_by_struct: dict[str, dict] = cap.get("properties", {})
        self.formats: dict[str, dict] = cap.get("formats", {})
        self.queue_families: list[dict] = cap.get("queueFamiliesProperties", [])

        # Flatten all feature booleans and properties so promoted Vulkan 1.x
        # structs and KHR/EXT alias structs resolve transparently.
        self.flat_features: dict[str, bool] = {}
        for fields in self.features_by_struct.values():
            if not isinstance(fields, dict):
                continue
            for k, v in fields.items():
                if isinstance(v, bool):
                    self.flat_features[k] = self.flat_features.get(k, False) or v

        self.limits: dict = self.props_by_struct.get(
            "VkPhysicalDeviceProperties", {}
        ).get("limits", {})

        self.flat_props: dict = {}
        for fields in self.props_by_struct.values():
            if not isinstance(fields, dict):
                continue
            for k, v in fields.items():
                if k == "limits" and isinstance(v, dict):
                    for lk, lv in v.items():
                        self.flat_props[lk] = lv
                else:
                    self.flat_props[k] = v

        self.device_name = self.props_by_struct.get(
            "VkPhysicalDeviceProperties", {}
        ).get("deviceName", self.label)

    def has_api(self, major: int, minor: int) -> bool:
        return (self.api_version[0], self.api_version[1]) >= (major, minor)

    def has_extension(self, ext: str) -> bool:
        return ext in self.extensions

    def get_feature(self, field: str, struct_hint: str | None = None) -> bool:
        if struct_hint and struct_hint in self.features_by_struct:
            val = self.features_by_struct[struct_hint].get(field)
            if isinstance(val, bool):
                return val
        return bool(self.flat_features.get(field, False))

    def get_prop(self, field: str, struct_hint: str | None = None):
        if struct_hint and struct_hint in self.props_by_struct:
            if field in self.props_by_struct[struct_hint]:
                return self.props_by_struct[struct_hint][field]
        if field in self.limits:
            return self.limits[field]
        return self.flat_props.get(field)

    def has_format_features(self, fmt: str, tiling_key: str, req_bits: list[str]) -> bool:
        fprops = self.formats.get(fmt, {}).get("VkFormatProperties", {})
        present = set(fprops.get(tiling_key, []))
        return all(b in present for b in req_bits)


def check_prop_value(name: str, actual, req) -> bool:
    if actual is None:
        return False
    if isinstance(req, bool):
        return bool(actual) == req
    if isinstance(req, list):
        if isinstance(actual, list):
            if all(isinstance(x, str) for x in req):
                return set(req).issubset(set(actual))
            if len(actual) >= len(req):
                return all(a >= r for a, r in zip(actual, req))
        return False
    if isinstance(req, (int, float)):
        if isinstance(actual, str):
            try:
                actual = int(actual, 0)
            except ValueError:
                return False
        if name in MAX_TYPE_LIMITS:
            return actual <= req
        return actual >= req
    return actual == req


def eval_zink_capability(caps: DeviceCaps, cap_def: dict) -> list[str]:
    missing = []

    for ext in cap_def.get("extensions", {}):
        if not caps.has_extension(ext):
            missing.append(f"ext:{ext}")

    for struct_name, fields in cap_def.get("features", {}).items():
        for field, req in fields.items():
            if req is True and not caps.get_feature(field, struct_name):
                missing.append(f"feat:{field}")

    for struct_name, fields in cap_def.get("properties", {}).items():
        for field, req in fields.items():
            if field == "limits" and isinstance(req, dict):
                for lk, lv in req.items():
                    actual = caps.get_prop(lk)
                    if not check_prop_value(lk, actual, lv):
                        missing.append(f"limit:{lk}({actual}<{lv})")
            else:
                prop_key = field
                if struct_name == "VkPhysicalDeviceSubgroupProperties":
                    if field == "supportedOperations":
                        prop_key = "subgroupSupportedOperations"
                    elif field == "supportedStages":
                        prop_key = "subgroupSupportedStages"
                actual = caps.get_prop(prop_key, struct_name)
                if actual is None:
                    actual = caps.get_prop(field, struct_name)
                if not check_prop_value(prop_key, actual, req):
                    missing.append(f"prop:{field}({actual}!={req})")

    for fmt, fmt_def in cap_def.get("formats", {}).items():
        vk_fp = fmt_def.get("VkFormatProperties", {})
        for tiling_key, req_bits in vk_fp.items():
            if not caps.has_format_features(fmt, tiling_key, req_bits):
                bits_s = ",".join(req_bits)
                missing.append(f"fmt:{fmt}[{tiling_key}:{bits_s}]")

    return missing


def eval_zink_profiles(caps: DeviceCaps, zink_json: dict) -> list[dict]:
    cap_defs = zink_json["capabilities"]
    profiles = zink_json["profiles"]
    order = [
        "VP_ZINK_gl21_baseline",
        "VP_ZINK_gl30_baseline",
        "VP_ZINK_gl31_baseline",
        "VP_ZINK_gl32_baseline",
        "VP_ZINK_gl33_baseline",
        "VP_ZINK_gl40_baseline",
        "VP_ZINK_gl41_baseline",
        "VP_ZINK_gl42_baseline",
        "VP_ZINK_gl43_baseline",
        "VP_ZINK_gl44_baseline",
        "VP_ZINK_gl45_baseline",
        "VP_ZINK_gl46_baseline",
        "VP_ZINK_gl46_optimal",
        "VP_ZINK_gles20_baseline",
        "VP_ZINK_gles30_baseline",
        "VP_ZINK_gles31_baseline",
        "VP_ZINK_gles32_baseline",
    ]
    results = []
    for pname in order:
        if pname not in profiles:
            continue
        pdef = profiles[pname]
        req_api = parse_api_version(pdef["api-version"])
        missing = []
        if not caps.has_api(req_api[0], req_api[1]):
            missing.append(f"api:{pdef['api-version']}(got {caps.api_version_str})")
        for item in pdef.get("capabilities", []):
            if isinstance(item, str):
                missing.extend(eval_zink_capability(caps, cap_defs[item]))
            elif isinstance(item, list):
                alt_missing = [eval_zink_capability(caps, cap_defs[a]) for a in item]
                if all(len(m) > 0 for m in alt_missing):
                    best_len = min(len(m) for m in alt_missing)
                    parts = ["(" + ",".join(m) + ")" for m in alt_missing if len(m) == best_len]
                    missing.append(" or ".join(parts))
        seen = set()
        uniq = []
        for m in missing:
            if m not in seen:
                seen.add(m)
                uniq.append(m)
        results.append({
            "name": pname,
            "label": pdef.get("label", pname),
            "passed": len(uniq) == 0,
            "missing": uniq,
        })
    return results


def eval_custom_profile(caps: DeviceCaps, spec: dict) -> dict:
    missing = []
    notes = []

    if "api" in spec:
        maj, minor = spec["api"]
        if not caps.has_api(maj, minor):
            missing.append(f"api:{maj}.{minor}(got {caps.api_version_str})")

    for ext in spec.get("extensions", []):
        if isinstance(ext, tuple):
            if not any(caps.has_extension(e) for e in ext):
                missing.append("ext:" + "/".join(ext))
        else:
            if not caps.has_extension(ext):
                missing.append(f"ext:{ext}")

    for ext in spec.get("platform_extensions", []):
        if not caps.has_extension(ext):
            notes.append(f"platform-ext:{ext}")

    for feat in spec.get("features", []):
        if isinstance(feat, tuple):
            if not any(caps.get_feature(f) for f in feat):
                missing.append("feat:" + "/".join(feat))
        else:
            if not caps.get_feature(feat):
                missing.append(f"feat:{feat}")

    for lk, lv in spec.get("limits", {}).items():
        actual = caps.get_prop(lk)
        if not check_prop_value(lk, actual, lv):
            missing.append(f"limit:{lk}({actual}<{lv})")

    for fmt, tiling_key, req_bits in spec.get("formats", []):
        if not caps.has_format_features(fmt, tiling_key, req_bits):
            bits_s = ",".join(req_bits)
            missing.append(f"fmt:{fmt}[{tiling_key}:{bits_s}]")

    return {
        "name": spec["name"],
        "label": spec["label"],
        "passed": len(missing) == 0,
        "missing": missing,
        "notes": notes,
    }


DXVK_PROFILES = [
    {
        "name": "DXVK_2x_Core",
        "label": "DXVK 2.x Core Vulkan 1.3 baseline (non-WSI)",
        "api": (1, 3),
        "extensions": [
            ("VK_EXT_robustness2", "VK_KHR_robustness2"),
            "VK_EXT_transform_feedback",
            "VK_EXT_custom_border_color",
            "VK_EXT_depth_clip_enable",
            "VK_EXT_extended_dynamic_state",
            "VK_EXT_extended_dynamic_state2",
            ("VK_EXT_line_rasterization", "VK_KHR_line_rasterization"),
            ("VK_EXT_vertex_attribute_divisor", "VK_KHR_vertex_attribute_divisor"),
        ],
        "platform_extensions": [
            "VK_KHR_swapchain",
            "VK_KHR_swapchain_mutable_format",
        ],
        "features": [
            "robustBufferAccess",
            "fullDrawIndexUint32",
            "imageCubeArray",
            "independentBlend",
            "geometryShader",
            "sampleRateShading",
            "dualSrcBlend",
            "multiDrawIndirect",
            "drawIndirectFirstInstance",
            "depthClamp",
            "depthBiasClamp",
            "fillModeNonSolid",
            "samplerAnisotropy",
            "textureCompressionBC",
            "occlusionQueryPrecise",
            "fragmentStoresAndAtomics",
            "shaderImageGatherExtended",
            "shaderStorageImageExtendedFormats",
            "shaderStorageImageReadWithoutFormat",
            "shaderStorageImageWriteWithoutFormat",
            "shaderClipDistance",
            "shaderCullDistance",
            "shaderInt16",
            "samplerMirrorClampToEdge",
            "drawIndirectCount",
            "scalarBlockLayout",
            "timelineSemaphore",
            "bufferDeviceAddress",
            "hostQueryReset",
            "uniformBufferStandardLayout",
            "shaderDemoteToHelperInvocation",
            "shaderTerminateInvocation",
            "synchronization2",
            "dynamicRendering",
            "maintenance4",
            "robustImageAccess",
            "robustBufferAccess2",
            "nullDescriptor",
            "transformFeedback",
            "customBorderColors",
            "customBorderColorWithoutFormat",
            "depthClipEnable",
            "extendedDynamicState",
            "extendedDynamicState2",
            "rectangularLines",
            "bresenhamLines",
            "vertexAttributeInstanceRateDivisor",
        ],
        "limits": {
            "maxImageDimension1D": 16384,
            "maxImageDimension2D": 16384,
            "maxImageDimension3D": 2048,
            "maxImageDimensionCube": 16384,
            "maxImageArrayLayers": 2048,
            "maxUniformBufferRange": 65536,
            "maxPerStageDescriptorUniformBuffers": 15,
            "maxPerStageDescriptorSamplers": 16,
            "maxPerStageDescriptorSampledImages": 128,
            "maxVertexInputAttributes": 32,
            "maxVertexInputBindings": 32,
            "maxColorAttachments": 8,
            "maxFramebufferWidth": 16384,
            "maxFramebufferHeight": 16384,
            "maxSamplerAnisotropy": 16.0,
            "timestampComputeAndGraphics": True,
        },
    },
    {
        "name": "DXVK_D3D11_FL11_0",
        "label": "DXVK Direct3D 11 Feature Level 11_0 additions",
        "api": (1, 3),
        "features": [
            "tessellationShader",
            "multiViewport",
            "shaderTessellationAndGeometryPointSize",
            "shaderOutputViewportIndex",
            "shaderOutputLayer",
            "geometryStreams",
            "shaderInt64",
        ],
        "limits": {
            "maxViewports": 16,
            "maxClipDistances": 8,
            "maxCullDistances": 8,
            "maxCombinedClipAndCullDistances": 8,
            "maxPerStageDescriptorStorageBuffers": 8,
            "maxPerStageDescriptorStorageImages": 8,
        },
        "formats": [
            ("VK_FORMAT_BC1_RGBA_UNORM_BLOCK", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_BC2_UNORM_BLOCK", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_BC3_UNORM_BLOCK", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_BC4_UNORM_BLOCK", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_BC5_UNORM_BLOCK", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_BC6H_UFLOAT_BLOCK", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_BC7_UNORM_BLOCK", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_D32_SFLOAT_S8_UINT", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT", "VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
            ("VK_FORMAT_B10G11R11_UFLOAT_PACK32", "optimalTilingFeatures", ["VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT", "VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT"]),
        ],
    },
    {
        "name": "DXVK_D3D11_FL11_1",
        "label": "DXVK Direct3D 11 Feature Level 11_1 additions",
        "api": (1, 3),
        "features": [
            "logicOp",
            "vertexPipelineStoresAndAtomics",
        ],
        "limits": {
            "maxPerStageDescriptorStorageBuffers": 64,
            "maxPerStageDescriptorStorageImages": 64,
        },
    },
    {
        "name": "DXVK_Optional",
        "label": "DXVK Optional / Perf / Extended D3D11 features",
        "extensions": [
            "VK_EXT_graphics_pipeline_library",
            "VK_EXT_shader_module_identifier",
            "VK_EXT_attachment_feedback_loop_layout",
            "VK_EXT_depth_bias_control",
            "VK_EXT_extended_dynamic_state3",
            "VK_EXT_non_seamless_cube_map",
            "VK_EXT_provoking_vertex",
            "VK_EXT_color_write_enable",
            "VK_EXT_memory_budget",
            "VK_EXT_shader_stencil_export",
            "VK_EXT_nested_command_buffer",
            "VK_KHR_maintenance5",
            "VK_KHR_maintenance6",
            "VK_EXT_conservative_rasterization",
            "VK_EXT_sampler_filter_minmax",
        ],
        "features": [
            "graphicsPipelineLibrary",
            "robustImageAccess2",
            "pipelineStatisticsQuery",
            "depthBounds",
            "shaderFloat64",
            "shaderFloat16",
            "shaderStorageImageMultisample",
            "samplerFilterMinmax",
            "nestedCommandBuffer",
            "depthBiasExact",
            "provokingVertexLast",
            "nonSeamlessCubeMap",
            "attachmentFeedbackLoopLayout",
            "colorWriteEnable",
        ],
    },
]

ANDROID_PROFILES = [
    {
        "name": "Android_15_ABP2022",
        "label": "Android 15 (Vulkan 1.3 + Android Baseline 2022, GPU-side)",
        "api": (1, 3),
        "extensions": [
            "VK_KHR_driver_properties",
            "VK_KHR_create_renderpass2",
            "VK_KHR_depth_stencil_resolve",
            "VK_KHR_dynamic_rendering",
            "VK_KHR_synchronization2",
            "VK_KHR_maintenance4",
            "VK_KHR_sampler_ycbcr_conversion",
            "VK_KHR_external_memory",
            "VK_KHR_external_memory_fd",
            "VK_KHR_external_semaphore",
            "VK_KHR_external_semaphore_fd",
            "VK_KHR_external_fence",
            "VK_KHR_external_fence_fd",
            "VK_EXT_astc_decode_mode",
            "VK_EXT_custom_border_color",
            ("VK_EXT_line_rasterization", "VK_KHR_line_rasterization"),
            ("VK_EXT_index_type_uint8", "VK_KHR_index_type_uint8"),
            "VK_EXT_provoking_vertex",
            "VK_EXT_queue_family_foreign",
            ("VK_EXT_robustness2", "VK_KHR_robustness2"),
            "VK_EXT_scalar_block_layout",
            "VK_EXT_subgroup_size_control",
            ("VK_EXT_vertex_attribute_divisor", "VK_KHR_vertex_attribute_divisor"),
            "VK_EXT_ycbcr_2plane_444_formats",
            "VK_EXT_ycbcr_image_arrays",
        ],
        "platform_extensions": [
            "VK_ANDROID_external_memory_android_hardware_buffer",
            "VK_ANDROID_native_buffer",
            "VK_KHR_swapchain",
            "VK_KHR_incremental_present",
            "VK_GOOGLE_display_timing",
        ],
        "features": [
            "robustBufferAccess",
            "fullDrawIndexUint32",
            "imageCubeArray",
            "independentBlend",
            "sampleRateShading",
            "drawIndirectFirstInstance",
            "depthClamp",
            "depthBiasClamp",
            "samplerAnisotropy",
            "textureCompressionETC2",
            "textureCompressionASTC_LDR",
            "fragmentStoresAndAtomics",
            "shaderImageGatherExtended",
            "shaderStorageImageExtendedFormats",
            "shaderUniformBufferArrayDynamicIndexing",
            "shaderSampledImageArrayDynamicIndexing",
            "shaderStorageBufferArrayDynamicIndexing",
            "shaderStorageImageArrayDynamicIndexing",
            "shaderInt16",
            "storageBuffer16BitAccess",
            "uniformAndStorageBuffer16BitAccess",
            "multiview",
            "variablePointers",
            "variablePointersStorageBuffer",
            "samplerYcbcrConversion",
            "shaderDrawParameters",
            "samplerMirrorClampToEdge",
            "storageBuffer8BitAccess",
            "uniformAndStorageBuffer8BitAccess",
            "shaderFloat16",
            "shaderInt8",
            "descriptorIndexing",
            "descriptorBindingPartiallyBound",
            "descriptorBindingVariableDescriptorCount",
            "runtimeDescriptorArray",
            "scalarBlockLayout",
            "imagelessFramebuffer",
            "uniformBufferStandardLayout",
            "shaderSubgroupExtendedTypes",
            "separateDepthStencilLayouts",
            "hostQueryReset",
            "timelineSemaphore",
            "bufferDeviceAddress",
            "vulkanMemoryModel",
            "vulkanMemoryModelDeviceScope",
            "robustImageAccess",
            "inlineUniformBlock",
            "pipelineCreationCacheControl",
            "privateData",
            "shaderDemoteToHelperInvocation",
            "shaderTerminateInvocation",
            "subgroupSizeControl",
            "computeFullSubgroups",
            "synchronization2",
            "shaderZeroInitializeWorkgroupMemory",
            "dynamicRendering",
            "shaderIntegerDotProduct",
            "maintenance4",
            "ycbcr2plane444Formats",
            "ycbcrImageArrays",
        ],
        "limits": {
            "maxImageDimension1D": 4096,
            "maxImageDimension2D": 4096,
            "maxImageDimension3D": 256,
            "maxImageDimensionCube": 4096,
            "maxImageArrayLayers": 256,
            "maxUniformBufferRange": 16384,
            "maxPushConstantsSize": 128,
            "maxBoundDescriptorSets": 4,
            "maxColorAttachments": 4,
            "maxComputeWorkGroupInvocations": 128,
            "standardSampleLocations": True,
        },
    },
    {
        "name": "Android_16_VK14",
        "label": "Android 16 target (Vulkan 1.4 mandatory + recommended GPU-side)",
        "api": (1, 4),
        "extensions": [
            "VK_KHR_dynamic_rendering_local_read",
            "VK_KHR_global_priority",
            "VK_KHR_index_type_uint8",
            "VK_KHR_line_rasterization",
            "VK_KHR_load_store_op_none",
            "VK_KHR_maintenance5",
            "VK_KHR_maintenance6",
            "VK_KHR_map_memory2",
            "VK_KHR_push_descriptor",
            "VK_KHR_shader_expect_assume",
            "VK_KHR_shader_float_controls2",
            "VK_KHR_shader_subgroup_rotate",
            "VK_KHR_vertex_attribute_divisor",
            "VK_EXT_host_image_copy",
            "VK_EXT_pipeline_robustness",
            "VK_EXT_nested_command_buffer",
            "VK_EXT_ycbcr_2plane_444_formats",
            "VK_EXT_ycbcr_image_arrays",
            "VK_KHR_sampler_ycbcr_conversion",
            "VK_EXT_rasterization_order_attachment_access",
        ],
        "platform_extensions": [
            "VK_ANDROID_external_memory_android_hardware_buffer",
            "VK_ANDROID_native_buffer",
            "VK_ANDROID_external_format_resolve",
            "VK_KHR_swapchain",
        ],
        "features": [
            "globalPriorityQuery",
            "shaderSubgroupRotate",
            "shaderSubgroupRotateClustered",
            "shaderFloatControls2",
            "shaderExpectAssume",
            "rectangularLines",
            "bresenhamLines",
            "vertexAttributeInstanceRateDivisor",
            "indexTypeUint8",
            "dynamicRenderingLocalRead",
            "maintenance5",
            "maintenance6",
            "pipelineRobustness",
            "hostImageCopy",
            "pushDescriptor",
            "nestedCommandBuffer",
            "nestedCommandBufferRendering",
            "nestedCommandBufferSimultaneousUse",
            "ycbcr2plane444Formats",
            "ycbcrImageArrays",
            "largePoints",
        ],
        "limits": {
            "maxImageDimension1D": 8192,
            "maxImageDimension2D": 8192,
            "maxImageDimension3D": 512,
            "maxImageDimensionCube": 8192,
            "maxImageArrayLayers": 2048,
            "maxUniformBufferRange": 65536,
            "maxPushConstantsSize": 256,
            "maxBoundDescriptorSets": 7,
            "maxPerStageDescriptorUniformBuffers": 15,
            "maxPerStageResources": 200,
            "maxDescriptorSetUniformBuffers": 90,
            "maxDescriptorSetStorageBuffers": 96,
            "maxDescriptorSetStorageImages": 144,
            "maxFragmentCombinedOutputResources": 16,
            "maxComputeWorkGroupInvocations": 256,
            "maxFramebufferWidth": 7680,
            "maxFramebufferHeight": 7680,
            "maxColorAttachments": 8,
            "maxPushDescriptors": 32,
            "timestampComputeAndGraphics": True,
            "standardSampleLocations": True,
        },
    },
]

KEY_AUDIT_ITEMS = [
    ("apiVersion", "prop", "apiVersion"),
    ("sampleRateShading", "feat", "sampleRateShading"),
    ("dualSrcBlend", "feat", "dualSrcBlend"),
    ("logicOp", "feat", "logicOp"),
    ("independentBlend", "feat", "independentBlend"),
    ("occlusionQueryPrecise", "feat", "occlusionQueryPrecise"),
    ("shaderFloat16", "feat", "shaderFloat16"),
    ("shaderFmaFloat16", "feat", "shaderFmaFloat16"),
    ("VK_EXT_nested_command_buffer", "ext", "VK_EXT_nested_command_buffer"),
    ("nestedCommandBuffer", "feat", "nestedCommandBuffer"),
    ("nestedCommandBufferRendering", "feat", "nestedCommandBufferRendering"),
    ("nestedCommandBufferSimultaneousUse", "feat", "nestedCommandBufferSimultaneousUse"),
    ("VK_EXT_ycbcr_2plane_444_formats", "ext", "VK_EXT_ycbcr_2plane_444_formats"),
    ("ycbcr2plane444Formats", "feat", "ycbcr2plane444Formats"),
    ("VK_EXT_ycbcr_image_arrays", "ext", "VK_EXT_ycbcr_image_arrays"),
    ("ycbcrImageArrays", "feat", "ycbcrImageArrays"),
    ("VK_EXT_sampler_filter_minmax", "ext", "VK_EXT_sampler_filter_minmax"),
    ("samplerFilterMinmax", "feat", "samplerFilterMinmax"),
    ("timestampComputeAndGraphics", "prop", "timestampComputeAndGraphics"),
    ("multiDrawIndirect", "feat", "multiDrawIndirect"),
    ("drawIndirectCount", "feat", "drawIndirectCount"),
    ("robustBufferAccess2", "feat", "robustBufferAccess2"),
    ("nullDescriptor", "feat", "nullDescriptor"),
    ("textureCompressionBC", "feat", "textureCompressionBC"),
    ("conditionalRendering", "feat", "conditionalRendering"),
    ("inheritedQueries", "feat", "inheritedQueries"),
    ("geometryShader", "feat", "geometryShader"),
    ("multiViewport", "feat", "multiViewport"),
    ("tessellationShader", "feat", "tessellationShader"),
    ("transformFeedback", "feat", "transformFeedback"),
    ("fillModeNonSolid", "feat", "fillModeNonSolid"),
    ("shaderClipDistance", "feat", "shaderClipDistance"),
    ("shaderCullDistance", "feat", "shaderCullDistance"),
    ("pipelineStatisticsQuery", "feat", "pipelineStatisticsQuery"),
    ("sparseBinding", "feat", "sparseBinding"),
    ("bufferDeviceAddressCaptureReplay", "feat", "bufferDeviceAddressCaptureReplay"),
    ("VK_KHR_copy_memory_indirect", "ext", "VK_KHR_copy_memory_indirect"),
    ("VK_KHR_cooperative_matrix", "ext", "VK_KHR_cooperative_matrix"),
    ("VK_EXT_conservative_rasterization", "ext", "VK_EXT_conservative_rasterization"),
    ("VK_EXT_rgba10x6_formats", "ext", "VK_EXT_rgba10x6_formats"),
]


def query_item(caps: DeviceCaps, kind: str, key: str):
    if kind == "ext":
        return caps.has_extension(key)
    if kind == "feat":
        return caps.get_feature(key)
    if kind == "prop":
        if key == "apiVersion":
            return caps.api_version_str
        return caps.get_prop(key)
    return None


def print_report(caps: DeviceCaps, dxvk_res: list[dict], zink_res: list[dict],
                 android_res: list[dict]):
    print(f"=== PanVK Feature Audit: {caps.device_name} (Vulkan {caps.api_version_str}, {len(caps.extensions)} device extensions) ===")
    print()
    for title, group in [("DXVK", dxvk_res), ("Zink (from VP_ZINK_requirements.json)", zink_res), ("Android 15 / 16", android_res)]:
        print(f"--- {title} ---")
        for r in group:
            status = "PASS" if r["passed"] else f"GAP ({len(r['missing'])})"
            print(f"  [{status:8s}] {r['name']}: {r['label']}")
            if r["missing"]:
                print(f"             missing: {', '.join(r['missing'])}")
            if r.get("notes"):
                print(f"             platform/WSI (offscreen shim): {', '.join(r['notes'])}")
        print()


def format_markdown(runs: list[tuple[str, DeviceCaps, list[dict], list[dict], list[dict]]]) -> str:
    lines = [
        "# PanVK v9 (Mali-G57 JM) Feature Audit Report",
        "",
        "Generated by `smoke/panvk-feature-audit.py` from `vulkaninfo --json` and Mesa `VP_ZINK_requirements.json`.",
        "",
        "## Configurations",
        "",
        "| Mode | Device | API Version | Device Extensions |",
        "|---|---|---|---|",
    ]
    for label, caps, _, _, _ in runs:
        lines.append(f"| `{label}` | {caps.device_name} | {caps.api_version_str} | {len(caps.extensions)} |")

    lines += ["", "## Key Capabilities Comparison", ""]
    header = "| Capability | " + " | ".join(f"`{lbl}`" for lbl, *_ in runs) + " |"
    sep = "|---|" + "|".join(["---"] * len(runs)) + "|"
    lines += [header, sep]
    for name, kind, key in KEY_AUDIT_ITEMS:
        vals = []
        for _, caps, _, _, _ in runs:
            v = query_item(caps, kind, key)
            vals.append("yes" if v is True else ("no" if v is False else str(v)))
        lines.append(f"| `{name}` | " + " | ".join(vals) + " |")

    for section_title, idx in [("DXVK Profiles", 2), ("Zink Profiles (VP_ZINK_requirements.json)", 3), ("Android 15 / 16 Profiles (GPU-side)", 4)]:
        lines += ["", f"## {section_title}", ""]
        pnames = [r["name"] for r in runs[0][idx]]
        header = "| Profile | " + " | ".join(f"`{lbl}`" for lbl, *_ in runs) + " |"
        sep = "|---|" + "|".join(["---"] * len(runs)) + "|"
        lines += [header, sep]
        for pi, pname in enumerate(pnames):
            cells = []
            for run in runs:
                r = run[idx][pi]
                if r["passed"]:
                    cells.append("PASS")
                else:
                    cells.append(f"GAP ({len(r['missing'])})")
            lines.append(f"| `{pname}` | " + " | ".join(cells) + " |")

        ref_idx = 1 if len(runs) > 1 else 0
        ref_label = runs[ref_idx][0]
        lines += ["", f"### Detailed Gaps (`{ref_label}`)", ""]
        for r in runs[ref_idx][idx]:
            if r["passed"]:
                note_s = f" *(platform/WSI only: {', '.join(r['notes'])})*" if r.get("notes") else ""
                lines.append(f"- **`{r['name']}`**: PASS{note_s}")
            else:
                missing_s = ", ".join(f"`{m}`" for m in r["missing"])
                lines.append(f"- **`{r['name']}`**: missing {len(r['missing'])}: {missing_s}")
                if r.get("notes"):
                    notes_s = ", ".join(f"`{n}`" for n in r["notes"])
                    lines.append(f"  - platform/WSI (offscreen shim): {notes_s}")

    lines.append("")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description="Audit PanVK Vulkan capabilities against DXVK, Zink, and Android 15/16.")
    ap.add_argument("--build", help="Mesa build directory (runs vulkaninfo via shim-env.sh)")
    ap.add_argument("--json", help="Existing vulkaninfo --json file (instead of running shim)")
    ap.add_argument("--gpu", default="9093", help="PAN_GPU_ID for shim (default: 9093 = Mali-G57 v9)")
    ap.add_argument("--driver-minor", type=int, default=None, help="PAN_SHIM_DRIVER_MINOR (e.g. 3 for UAPI >= 1.3 timestamps)")
    ap.add_argument("--gs-xfb", action="store_true", help="Set panvk_enable_gs_xfb=true")
    ap.add_argument("--matrix", action="store_true", help="Compare v9 (UAPI 1.1), v9 (UAPI 1.3+), v9 (UAPI 1.3+ + gs_xfb), and v10")
    ap.add_argument("--zink-json", default=str(DEFAULT_ZINK_JSON), help="Path to Mesa VP_ZINK_requirements.json")
    ap.add_argument("--markdown", help="Write Markdown audit table to this path")
    args = ap.parse_args()

    if not args.build and not args.json:
        ap.error("Specify --build <builddir> or --json <vkinfo.json>")

    with open(args.zink_json, "r", encoding="utf-8") as f:
        zink_json = json.load(f)

    def eval_one(vkinfo: dict):
        caps = DeviceCaps(vkinfo)
        dxvk_res = [eval_custom_profile(caps, s) for s in DXVK_PROFILES]
        zink_res = eval_zink_profiles(caps, zink_json)
        android_res = [eval_custom_profile(caps, s) for s in ANDROID_PROFILES]
        return caps, dxvk_res, zink_res, android_res

    runs = []
    if args.matrix:
        if not args.build:
            ap.error("--matrix requires --build")
        configs = [
            ("v9-uapi1.1", "9093", 1, False),
            ("v9-uapi1.3+", "9093", 3, False),
            ("v9-uapi1.3+gs", "9093", 3, True),
            ("v10-ref", "a867", None, False),
        ]
        for label, gpu, minor, gs in configs:
            vkinfo = run_vulkaninfo_json(args.build, gpu, minor, gs)
            caps, d, z, a = eval_one(vkinfo)
            runs.append((label, caps, d, z, a))
            print_report(caps, d, z, a)
    else:
        if args.json:
            with open(args.json, "r", encoding="utf-8") as f:
                vkinfo = json.load(f)
            label = Path(args.json).stem
        else:
            vkinfo = run_vulkaninfo_json(args.build, args.gpu, args.driver_minor, args.gs_xfb)
            label = f"gpu-{args.gpu}"
        caps, d, z, a = eval_one(vkinfo)
        runs.append((label, caps, d, z, a))
        print_report(caps, d, z, a)

    if args.markdown:
        md = format_markdown(runs)
        Path(args.markdown).parent.mkdir(parents=True, exist_ok=True)
        with open(args.markdown, "w", encoding="utf-8") as f:
            f.write(md)
        print(f"Wrote Markdown report to {args.markdown}")


if __name__ == "__main__":
    main()
