#!/usr/bin/env python3
"""What keeps a Zink context below each GL / GLES version.

  zink-req.py <mesa source> <gl log> <es log>

The two logs are the output of smoke/egl-info for a desktop and an ES
context created with MESA_GL_VERSION_OVERRIDE=4.6COMPAT /
MESA_GLES_VERSION_OVERRIDE=3.2: with the version forced, Mesa lists every
extension the driver enables whatever the version it would compute, and the
limits can be read. The requirements are parsed out of compute_version() and
compute_version_es2() of src/mesa/main/version.c, so the table follows the
tree. An extension flag has no fixed prefix (ARB_x can be GL_ARB_x in desktop
GL and GL_OES_x or GL_EXT_x in ES), and some flags have no string of their
own in either API; ALIAS names the strings that stand for a flag, and PANVK
names the Vulkan feature behind the flags Zink does not set on PanVK today.
"""
import re
import sys

ALIAS = {
    'ARB_vertex_shader': ['GL_ARB_vertex_shader'],
    'OES_texture_float': ['GL_OES_texture_float', 'GL_ARB_texture_float'],
    'OES_texture_half_float': ['GL_OES_texture_half_float', 'GL_ARB_texture_float'],
    'OES_texture_half_float_linear': ['GL_OES_texture_half_float_linear', 'GL_ARB_texture_float'],
    'EXT_sRGB': ['GL_EXT_sRGB', 'GL_EXT_texture_sRGB'],
    'EXT_texture_type_2_10_10_10_REV': ['GL_EXT_texture_type_2_10_10_10_REV'],
    'OES_depth_texture_cube_map': ['GL_OES_depth_texture_cube_map'],
    'MESA_shader_integer_functions': ['GL_MESA_shader_integer_functions', 'GL_ARB_gpu_shader5'],
    'EXT_color_buffer_float': ['GL_EXT_color_buffer_float'],
    'OES_sample_variables': ['GL_OES_sample_variables', 'GL_ARB_sample_shading'],
    'OES_texture_buffer': ['GL_OES_texture_buffer', 'GL_EXT_texture_buffer'],
    'OES_copy_image': ['GL_OES_copy_image', 'GL_EXT_copy_image'],
    'OES_geometry_shader': ['GL_OES_geometry_shader', 'GL_EXT_geometry_shader'],
    'OES_primitive_bounding_box': ['GL_OES_primitive_bounding_box', 'GL_EXT_primitive_bounding_box'],
    'OES_texture_cube_map_array': ['GL_OES_texture_cube_map_array', 'GL_EXT_texture_cube_map_array'],
}

XFB = 'VK_EXT_transform_feedback'
GS = 'geometryShader'
TESS = 'tessellationShader'
MVP = 'multiViewport with maxViewports >= 16'
CS1024 = 'maxComputeWorkGroupInvocations >= 1024'
PANVK = {
    'EXT_transform_feedback': XFB,
    'ARB_transform_feedback2': XFB,
    'ARB_transform_feedback3': XFB + ' (transformFeedback)',
    'ARB_transform_feedback_instanced': XFB,
    'ARB_enhanced_layouts': XFB,
    'ARB_transform_feedback_overflow_query': XFB,
    'ARB_timer_query': 'timestampComputeAndGraphics, timestampValidBits (kernel timestamp query)',
    'ARB_tessellation_shader': TESS,
    'ARB_viewport_array': MVP + ' and ' + GS,
    'ARB_fragment_layer_viewport': MVP + ' and ' + GS,
    'ARB_compute_shader': CS1024,
    'ARB_ES3_1_compatibility': CS1024 + ' (through ARB_compute_shader)',
    'ARB_cull_distance': 'shaderCullDistance',
    'OES_geometry_shader': GS + ' with maxGeometryShaderInvocations >= 32',
    'OES_primitive_bounding_box': 'ES 3.1 first (' + XFB + ')',
    'OES_texture_cube_map_array': GS + ', and ES 3.1 first',
    'ARB_gpu_shader_fp64': 'shaderFloat64 (Zink lowers doubles without it)',
    'ARB_pipeline_statistics_query': 'pipelineStatisticsQuery',
}


def read_log(path):
    exts, limits, version = set(), {}, '?'
    for line in open(path, errors='replace'):
        if line.startswith('GL_EXTENSIONS:'):
            exts = set(line.split()[1:])
        elif line.startswith('limit '):
            name, value = line[6:].split(':')
            limits[name] = int(value)
        elif line.startswith('GL_VERSION:'):
            version = line.split(':', 1)[1].strip()
    return exts, limits, version


def requirements(src, fn):
    body = src[src.index('\n' + fn + '('):]
    body = body[:body.index('\n}\n')]
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    out = []
    for m in re.finditer(r'const bool (\w+) =(.*?);', body, re.S):
        expr = m.group(2)
        out.append((m.group(1), re.findall(r'extensions->(\w+)', expr),
                    [' '.join(c.split()) for c in
                     re.findall(r'(consts->[^&|]*?>=\s*\d+)', expr, re.S)]))
    return out


CONST_LIMIT = {
    'consts->MaxColorAttachments': 'MAX_COLOR_ATTACHMENTS',
    'consts->MaxSamples': 'MAX_SAMPLES',
    'consts->MaxTextureSize': 'MAX_TEXTURE_SIZE',
    'consts->MaxRenderbufferSize': 'MAX_RENDERBUFFER_SIZE',
    'consts->MaxArrayTextureLayers': 'MAX_ARRAY_TEXTURE_LAYERS',
    'consts->MaxVertexAttribStride': 'MAX_VERTEX_ATTRIB_STRIDE',
    'consts->MaxComputeWorkGroupInvocations': 'MAX_COMPUTE_WORK_GROUP_INVOCATIONS',
    'consts->Program[MESA_SHADER_VERTEX].MaxUniformBlocks': 'MAX_VERTEX_UNIFORM_BLOCKS',
    'consts->Program[MESA_SHADER_VERTEX].MaxTextureImageUnits': 'MAX_VERTEX_TEXTURE_IMAGE_UNITS',
}
# Level counts become sizes: 15 cube levels = 16384, 12 3D levels = 2048.
LEVELS = {
    'consts->MaxCubeTextureLevels': 'MAX_CUBE_MAP_TEXTURE_SIZE',
    'consts->Max3DTextureLevels': 'MAX_3D_TEXTURE_SIZE',
}


def report(title, reqs, exts, limits):
    print(title)
    blocked = False
    for name, flags, consts in reqs:
        if not name.startswith('ver_') and name != 'es31_compute_shader':
            continue
        missing = []
        for flag in flags:
            names = ALIAS.get(flag, []) + ['GL_' + flag]
            if not any(n in exts for n in names):
                why = PANVK.get(flag)
                missing.append(flag + (' <- ' + why if why else ''))
        for c in consts:
            m = re.match(r'(.*?)\s*>=\s*(\d+)', c)
            key, need = m.group(1), int(m.group(2))
            if key in LEVELS:
                key, need = LEVELS[key], 1 << (need - 1)
            else:
                key = CONST_LIMIT.get(key)
            if key is None or limits.get(key, -1) < 0:
                continue
            if limits[key] < need:
                missing.append('%s = %d < %d' % (key, limits[key], need))
        if name == 'es31_compute_shader':
            if missing:
                print('  (compute for ES 3.1)   lacks: ' + '; '.join(missing))
            continue
        label = name[4:].replace('_', '.')
        state = 'ok' if not missing and not blocked else \
                ('lacks: ' + '; '.join(missing) if missing else 'only blocked by a lower version')
        print('  %s  %s' % (label, state))
        blocked = blocked or bool(missing)


def main():
    src = open(sys.argv[1] + '/src/mesa/main/version.c').read()
    gl_exts, gl_limits, _ = read_log(sys.argv[2])
    es_exts, es_limits, _ = read_log(sys.argv[3])
    report('desktop GL (what each version still lacks):',
           requirements(src, 'compute_version'), gl_exts, gl_limits)
    # The ES computation reads the same flags; the desktop list has the ARB
    # names, the ES list the OES/EXT ones.
    limits = dict(gl_limits)
    limits.update({k: v for k, v in es_limits.items() if v >= 0})
    report('GLES (what each version still lacks):',
           requirements(src, 'compute_version_es2'), gl_exts | es_exts, limits)


main()
