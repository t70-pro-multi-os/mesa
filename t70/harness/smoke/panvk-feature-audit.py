#!/usr/bin/env python3
"""
PanVK Vulkan capability audit.

Runs `vulkaninfo --json` on a Mesa build through shim-env.sh (or reads such
a file) and checks the result against
  - what DXVK requires at device creation and per Direct3D 11 feature level
    (src/dxvk/dxvk_device_info.cpp and src/d3d11/d3d11_features.cpp of DXVK),
  - the Zink profiles of Mesa (src/gallium/drivers/zink/VP_ZINK_requirements.json),
  - the Android profiles of KhronosGroup/Vulkan-Profiles (--profiles-dir),
and prints the values of the proprietary driver next to the key items.
"""

import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

# The harness (shim-env.sh) is the parent of this script's directory; the
# Zink profile comes from the Mesa tree (MESA_SRC, default ~/src/mesa).
ROOT = Path(__file__).resolve().parent.parent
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
    "pointSizeGranularity",
    "lineWidthGranularity",
}

# Limits that are a [min, max] range the device range must contain.
RANGE_LIMITS = {"viewportBoundsRange", "pointSizeRange", "lineWidthRange"}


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
        entry = self.formats.get(fmt)
        if entry is None:
            # vulkaninfo prints the core name of a promoted format.
            entry = self.formats.get(fmt.removesuffix("_EXT").removesuffix("_KHR"), {})
        fprops = entry.get("VkFormatProperties", {})
        present = set(fprops.get(tiling_key, []))
        return all(b in present for b in req_bits)


def check_prop_value(name: str, actual, req) -> bool:
    if actual is None:
        return False
    if isinstance(req, bool):
        return bool(actual) == req
    if isinstance(req, list):
        if name in RANGE_LIMITS and isinstance(actual, list):
            return actual[0] <= req[0] and actual[1] >= req[1]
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


def eval_capability(caps: DeviceCaps, cap_def: dict) -> list[str]:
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



# Extensions of the window system, the instance or the Android platform: a
# headless Linux build cannot have them, they are listed apart.
PLATFORM_EXT = {
    "VK_KHR_surface", "VK_KHR_android_surface", "VK_KHR_swapchain",
    "VK_KHR_get_physical_device_properties2", "VK_EXT_swapchain_colorspace",
    "VK_KHR_get_surface_capabilities2", "VK_KHR_incremental_present",
    "VK_GOOGLE_display_timing", "VK_KHR_external_semaphore_capabilities",
    "VK_KHR_external_memory_capabilities", "VK_KHR_external_fence_capabilities",
    "VK_ANDROID_external_memory_android_hardware_buffer",
    "VK_ANDROID_external_format_resolve", "VK_GOOGLE_surfaceless_query",
    "VK_EXT_surface_maintenance1", "VK_EXT_swapchain_maintenance1",
    "VK_KHR_swapchain_mutable_format", "VK_EXT_device_memory_report",
    "VK_EXT_external_memory_acquire_unmodified",
}


def uniq(seq):
    seen, out = set(), []
    for m in seq:
        if m not in seen:
            seen.add(m)
            out.append(m)
    return out


def eval_json_profile(caps, docs, pname):
    """docs: every loaded profile file. Follows the "profiles" parents."""
    doc = next(d for d in docs if pname in d["profiles"])
    pdef, cap_defs = doc["profiles"][pname], doc["capabilities"]
    missing = []
    for parent in pdef.get("profiles", []):
        missing += eval_json_profile(caps, docs, parent)["all"]
    req = parse_api_version(pdef["api-version"])
    if not caps.has_api(req[0], req[1]):
        missing.append(f"api:{req[0]}.{req[1]}")
    for item in pdef.get("capabilities", []):
        if isinstance(item, str):
            missing += eval_capability(caps, cap_defs[item])
        else:
            alts = [eval_capability(caps, cap_defs[a]) for a in item]
            alts = [[m for m in a if m[4:] not in PLATFORM_EXT] for a in alts]
            if all(alts):
                missing.append(" or ".join("(" + ",".join(a) + ")" for a in alts))
    missing = uniq(missing)
    plat = [m for m in missing if m.startswith("ext:") and m[4:] in PLATFORM_EXT]
    gpu = [m for m in missing if m not in plat]
    return {"name": pname, "missing": gpu, "platform": plat, "all": missing}


# DXVK master, src/dxvk/dxvk_device_info.cpp: the entries with `true`.
DXVK_REQUIRED = {
    "api": (1, 3),
    "features": """depthBiasClamp depthClamp dualSrcBlend fillModeNonSolid
        fragmentStoresAndAtomics fullDrawIndexUint32 geometryShader imageCubeArray
        independentBlend multiDrawIndirect multiViewport occlusionQueryPrecise
        robustBufferAccess sampleRateShading samplerAnisotropy shaderClipDistance
        shaderCullDistance shaderImageGatherExtended shaderInt16 shaderInt64
        shaderSampledImageArrayDynamicIndexing textureCompressionBC
        shaderDrawParameters storageBuffer16BitAccess
        bufferDeviceAddress descriptorIndexing storageBuffer8BitAccess
        descriptorBindingSampledImageUpdateAfterBind
        descriptorBindingUpdateUnusedWhilePending descriptorBindingPartiallyBound
        hostQueryReset runtimeDescriptorArray samplerMirrorClampToEdge
        scalarBlockLayout shaderInt8 timelineSemaphore uniformBufferStandardLayout
        vulkanMemoryModel
        inlineUniformBlock computeFullSubgroups dynamicRendering maintenance4
        shaderDemoteToHelperInvocation shaderZeroInitializeWorkgroupMemory
        subgroupSizeControl synchronization2
        depthClipEnable robustBufferAccess2 nullDescriptor maintenance5
        maintenance6""".split(),
    "extensions": [("VK_KHR_load_store_op_none", "VK_EXT_load_store_op_none")],
    "platform": ["VK_KHR_swapchain"],
}

# src/d3d11/d3d11_features.cpp, GetMaxFeatureLevel(): below 11_0 the level is
# 10_1 as soon as the device can be created.
DXVK_LEVELS = [
    ("D3D11 FL 11_0", "drawIndirectFirstInstance fragmentStoresAndAtomics "
                      "multiDrawIndirect tessellationShader".split(), []),
    ("D3D11 FL 11_1", "logicOp vertexPipelineStoresAndAtomics".split(), []),
    ("D3D11 FL 12_0", "sparseBinding sparseResidencyBuffer sparseResidencyImage2D "
                      "shaderResourceResidency shaderResourceMinLod "
                      "samplerFilterMinmax".split(), []),
    ("D3D11 FL 12_1", ["fragmentShaderPixelInterlock"],
     ["VK_EXT_conservative_rasterization"]),
]

# The `false` entries of dxvk_device_info.cpp that a GPU driver can have
# (window system, Windows and vendor entries left out).
DXVK_OPTIONAL = {
    "features": """depthBounds drawIndirectFirstInstance largePoints logicOp
        pipelineStatisticsQuery shaderFloat64
        shaderUniformBufferArrayDynamicIndexing
        shaderStorageBufferArrayDynamicIndexing
        shaderStorageImageArrayDynamicIndexing sparseBinding sparseResidencyBuffer
        sparseResidencyImage2D sparseResidencyImage3D sparseResidencyAliased
        shaderResourceResidency shaderResourceMinLod tessellationShader
        variableMultisampleRate vertexPipelineStoresAndAtomics wideLines
        storagePushConstant16 storagePushConstant8
        shaderUniformTexelBufferArrayDynamicIndexing
        shaderStorageTexelBufferArrayDynamicIndexing
        shaderUniformBufferArrayNonUniformIndexing
        shaderSampledImageArrayNonUniformIndexing
        shaderStorageBufferArrayNonUniformIndexing
        shaderStorageImageArrayNonUniformIndexing
        shaderUniformTexelBufferArrayNonUniformIndexing
        shaderStorageTexelBufferArrayNonUniformIndexing drawIndirectCount
        samplerFilterMinmax shaderFloat16 shaderOutputViewportIndex
        shaderOutputLayer robustImageAccess pipelineCreationCacheControl
        attachmentFeedbackLoopLayout borderColorSwizzle borderColorSwizzleFromImage
        customBorderColors customBorderColorWithoutFormat depthBiasControl
        leastRepresentableValueForceUnormRepresentation floatRepresentation
        depthBiasExact descriptorBuffer descriptorHeap
        dynamicRenderingUnusedAttachments
        extendedDynamicState3AlphaToCoverageEnable
        extendedDynamicState3DepthClipEnable
        extendedDynamicState3RasterizationSamples extendedDynamicState3SampleMask
        extendedDynamicState3LineRasterizationMode
        extendedDynamicState3SampleLocationsEnable fragmentShaderSampleInterlock
        fragmentShaderPixelInterlock graphicsPipelineLibrary rectangularLines
        smoothLines memoryPriority multiDraw nonSeamlessCubeMap
        pageableDeviceLocalMemory shaderModuleIdentifier transformFeedback
        geometryStreams vertexAttributeInstanceRateDivisor
        vertexAttributeInstanceRateZeroDivisor deviceFault
        dynamicRenderingLocalRead maintenance7 maintenance8 maintenance9
        maintenance10 maintenance11 shaderFloatControls2
        shaderSubgroupUniformControlFlow shaderUntypedPointers
        unifiedImageLayouts""".split(),
    "extensions": """VK_EXT_conservative_rasterization VK_EXT_memory_budget
        VK_EXT_sample_locations VK_EXT_shader_stencil_export
        VK_KHR_calibrated_timestamps VK_KHR_pipeline_library""".split(),
}


def eval_dxvk(caps):
    res = []
    miss = [] if caps.has_api(*DXVK_REQUIRED["api"]) else ["api:1.3"]
    miss += [f"feat:{f}" for f in DXVK_REQUIRED["features"] if not caps.get_feature(f)]
    for alts in DXVK_REQUIRED["extensions"]:
        if not any(caps.has_extension(e) for e in alts):
            miss.append("ext:" + "/".join(alts))
    push = caps.get_prop("maxPushConstantsSize")
    plat = [f"ext:{e}" for e in DXVK_REQUIRED["platform"] if not caps.has_extension(e)]
    res.append({"name": "DXVK device creation (D3D11 up to FL 10_1, D3D9)",
                "missing": miss, "platform": plat})
    acc = list(miss)
    for name, feats, exts in DXVK_LEVELS:
        acc = acc + [f"feat:{f}" for f in feats if not caps.get_feature(f)] + \
              [f"ext:{e}" for e in exts if not caps.has_extension(e)]
        res.append({"name": "DXVK " + name, "missing": uniq(acc), "platform": plat})
    opt = [f"feat:{f}" for f in DXVK_OPTIONAL["features"] if not caps.get_feature(f)] + \
          [f"ext:{e}" for e in DXVK_OPTIONAL["extensions"] if not caps.has_extension(e)]
    res.append({"name": "DXVK optional (used when present)", "missing": opt,
                "platform": [], "optional": True})
    return res, push


ZINK_ORDER = ["gl21", "gl30", "gl31", "gl32", "gl33", "gl40", "gl41", "gl42",
              "gl43", "gl44", "gl45", "gl46", "gles20", "gles30", "gles31",
              "gles32"]
ANDROID_ORDER = ["VP_ANDROID_baseline_2022", "VP_ANDROID_15_minimums",
                 "VP_ANDROID_16_minimums"]

# (row, kind, key, value of the proprietary driver r54p1 on the G57)
KEY_ITEMS = [
    ("apiVersion", "prop", "apiVersion", "1.3.303"),
    ("timestampComputeAndGraphics", "prop", "timestampComputeAndGraphics", True),
    ("geometryShader", "feat", "geometryShader", True),
    ("tessellationShader", "feat", "tessellationShader", True),
    ("transformFeedback", "feat", "transformFeedback", True),
    ("geometryStreams", "feat", "geometryStreams", False),
    ("multiDrawIndirect", "feat", "multiDrawIndirect", False),
    ("drawIndirectCount", "feat", "drawIndirectCount", False),
    ("multiViewport", "feat", "multiViewport", False),
    ("maxViewports", "prop", "maxViewports", 1),
    ("fillModeNonSolid", "feat", "fillModeNonSolid", False),
    ("shaderClipDistance", "feat", "shaderClipDistance", False),
    ("shaderCullDistance", "feat", "shaderCullDistance", False),
    ("textureCompressionBC", "feat", "textureCompressionBC", False),
    ("depthClipEnable", "feat", "depthClipEnable", True),
    ("robustBufferAccess2", "feat", "robustBufferAccess2", False),
    ("robustImageAccess2", "feat", "robustImageAccess2", False),
    ("nullDescriptor", "feat", "nullDescriptor", True),
    ("shaderInt64", "feat", "shaderInt64", True),
    ("shaderFloat64", "feat", "shaderFloat64", False),
    ("shaderFloat16", "feat", "shaderFloat16", True),
    ("vertexPipelineStoresAndAtomics", "feat", "vertexPipelineStoresAndAtomics", False),
    ("pipelineStatisticsQuery", "feat", "pipelineStatisticsQuery", False),
    ("depthBounds", "feat", "depthBounds", False),
    ("alphaToOne", "feat", "alphaToOne", False),
    ("wideLines", "feat", "wideLines", True),
    ("largePoints", "feat", "largePoints", True),
    ("sampleRateShading", "feat", "sampleRateShading", True),
    ("dualSrcBlend", "feat", "dualSrcBlend", True),
    ("logicOp", "feat", "logicOp", True),
    ("independentBlend", "feat", "independentBlend", True),
    ("occlusionQueryPrecise", "feat", "occlusionQueryPrecise", True),
    ("inheritedQueries", "feat", "inheritedQueries", False),
    ("samplerFilterMinmax", "feat", "samplerFilterMinmax", False),
    ("shaderOutputViewportIndex", "feat", "shaderOutputViewportIndex", True),
    ("shaderOutputLayer", "feat", "shaderOutputLayer", False),
    ("conditionalRendering", "feat", "conditionalRendering", False),
    ("primitivesGeneratedQuery", "feat", "primitivesGeneratedQuery", True),
    ("protectedMemory", "feat", "protectedMemory", True),
    ("nestedCommandBuffer", "feat", "nestedCommandBuffer", None),
    ("ycbcr2plane444Formats", "feat", "ycbcr2plane444Formats", None),
    ("ycbcrImageArrays", "feat", "ycbcrImageArrays", None),
    ("rasterizationOrderColorAttachmentAccess", "feat",
     "rasterizationOrderColorAttachmentAccess", True),
    ("extendedDynamicState3ProvokingVertexMode", "feat",
     "extendedDynamicState3ProvokingVertexMode", True),
    ("multisampledRenderToSingleSampled", "feat",
     "multisampledRenderToSingleSampled", True),
    ("hostImageCopy", "feat", "hostImageCopy", True),
    ("deviceFault", "feat", "deviceFault", True),
    ("sparseBinding", "feat", "sparseBinding", False),
    ("VK_EXT_rgba10x6_formats", "ext", "VK_EXT_rgba10x6_formats", True),
    ("VK_EXT_conservative_rasterization", "ext",
     "VK_EXT_conservative_rasterization", False),
    ("VK_EXT_fragment_density_map", "ext", "VK_EXT_fragment_density_map", True),
    ("VK_EXT_external_memory_host", "ext", "VK_EXT_external_memory_host", True),
    ("VK_KHR_calibrated_timestamps", "ext", "VK_KHR_calibrated_timestamps", True),
    ("maxVertexInputAttributes", "prop", "maxVertexInputAttributes", 32),
    ("maxVertexInputBindings", "prop", "maxVertexInputBindings", 32),
    ("maxDescriptorSetUniformBuffersDynamic", "prop",
     "maxDescriptorSetUniformBuffersDynamic", 32),
    ("maxDescriptorSetStorageBuffersDynamic", "prop",
     "maxDescriptorSetStorageBuffersDynamic", 32),
    ("maxComputeWorkGroupInvocations", "prop", "maxComputeWorkGroupInvocations", 384),
    ("maxPushConstantsSize", "prop", "maxPushConstantsSize", 256),
    ("maxClipDistances", "prop", "maxClipDistances", 0),
    ("maxTessellationGenerationLevel", "prop", "maxTessellationGenerationLevel", 64),
    ("maxGeometryOutputVertices", "prop", "maxGeometryOutputVertices", 256),
    ("maxTransformFeedbackBuffers", "prop", "maxTransformFeedbackBuffers", 4),
]


def cell(v):
    return "yes" if v is True else "no" if v is False else "-" if v is None else str(v)


def query(caps, kind, key):
    if kind == "ext":
        return caps.has_extension(key)
    if kind == "feat":
        return caps.get_feature(key)
    return caps.api_version_str if key == "apiVersion" else caps.get_prop(key)


def status(r):
    n = len(r["missing"])
    if r.get("optional"):
        return f"{n} absent"
    return "PASS" if n == 0 else f"GAP ({n})"


def markdown(runs, detail):
    labels = [r[0] for r in runs]
    row = lambda first, cells: f"| {first} | " + " | ".join(cells) + " |"
    sep = "|---" * (len(runs) + 1) + "|"
    out = ["## Configurations", "", "| Label | Device | API | Device extensions |",
           "|---|---|---|---|"]
    for label, caps, _ in runs:
        out.append(f"| `{label}` | {caps.device_name} | {caps.api_version_str} "
                   f"| {len(caps.extensions)} |")
    out += ["", "## Key items", "",
            "| Item | proprietary | " + " | ".join(f"`{l}`" for l in labels) + " |",
            "|---" * (len(runs) + 2) + "|"]
    for name, kind, key, blob in KEY_ITEMS:
        out.append(f"| `{name}` | {cell(blob)} | " +
                   " | ".join(cell(query(c, kind, key)) for _, c, _ in runs) + " |")
    for title in runs[0][2]:
        out += ["", f"## {title}", "", row("Requirement set", [f"`{l}`" for l in labels]), sep]
        for i, r0 in enumerate(runs[0][2][title]):
            out.append(row(r0["name"], [status(run[2][title][i]) for run in runs]))
        for label, _, groups in runs:
            if detail and label not in detail:
                continue
            out += ["", f"Missing on `{label}`:", ""]
            prev = None
            for r in groups[title]:
                cur = r["missing"]
                if not cur:
                    text = "nothing"
                elif prev is not None and not r.get("optional") and set(prev) <= set(cur):
                    add = [m for m in cur if m not in prev]
                    text = ("the set above" + (" + " if add else "") +
                            ", ".join(f"`{m}`" for m in add)) if prev else \
                           ", ".join(f"`{m}`" for m in cur)
                else:
                    text = ", ".join(f"`{m}`" for m in cur)
                if r["platform"]:
                    text += " (platform: " + ", ".join(m[4:] for m in r["platform"]) + ")"
                out.append(f"- {r['name']}: {text}")
                prev = cur
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("--config", action="append", default=[], metavar="SPEC",
                    help="label:builddir[:gpu=9093][:minor=N][:gs] (repeatable)")
    ap.add_argument("--json", action="append", default=[], metavar="LABEL:FILE",
                    help="an existing vulkaninfo --json file (repeatable)")
    ap.add_argument("--zink-json", default=str(DEFAULT_ZINK_JSON))
    ap.add_argument("--profiles-dir", help="directory with VP_ANDROID_*.json")
    ap.add_argument("--detail", action="append", default=[], metavar="LABEL",
                    help="list what is missing only for these labels")
    ap.add_argument("--save-json", help="directory to keep the vulkaninfo files in")
    ap.add_argument("--markdown", help="write the tables to this file")
    args = ap.parse_args()

    with open(args.zink_json, encoding="utf-8") as f:
        zink = json.load(f)
    android = []
    if args.profiles_dir:
        for p in sorted(Path(args.profiles_dir).glob("VP_ANDROID_*.json")):
            android.append(json.loads(p.read_text(encoding="utf-8")))

    inputs = []
    for spec in args.config:
        label, build, *opts = spec.split(":")
        o = dict(x.split("=") if "=" in x else (x, "1") for x in opts)
        info = run_vulkaninfo_json(build, o.get("gpu", "9093"),
                                   int(o["minor"]) if "minor" in o else None, "gs" in o)
        if args.save_json:
            Path(args.save_json).mkdir(parents=True, exist_ok=True)
            Path(args.save_json, f"vulkaninfo-{label}.json").write_text(json.dumps(info))
        inputs.append((label, info))
    for spec in args.json:
        label, path = spec.split(":", 1)
        inputs.append((label, json.loads(Path(path).read_text(encoding="utf-8"))))
    if not inputs:
        ap.error("give --config or --json")

    runs = []
    for label, info in inputs:
        caps = DeviceCaps(info)
        dxvk, _ = eval_dxvk(caps)
        groups = {"DXVK": dxvk}
        z = []
        for lvl in ZINK_ORDER:
            r = eval_json_profile(caps, [zink], f"VP_ZINK_{lvl}_baseline")
            r["name"] = f"Zink {lvl}"
            z.append(r)
        groups["Zink"] = z
        if android:
            groups["Android"] = [eval_json_profile(caps, android, p)
                                 for p in ANDROID_ORDER
                                 if any(p in d["profiles"] for d in android)]
        runs.append((label, caps, groups))

    md = markdown(runs, args.detail)
    if args.markdown:
        Path(args.markdown).write_text(md, encoding="utf-8")
    else:
        print(md)


if __name__ == "__main__":
    main()
