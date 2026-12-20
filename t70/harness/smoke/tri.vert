#version 450
#extension GL_ARB_shader_draw_parameters : require
layout(location = 0) in vec4 in_pos;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec2 in_inst_offset; /* per-instance */
layout(set = 0, binding = 0) uniform UBO { mat4 mvp; } ubo;
layout(push_constant) uniform PC { vec4 tint; } pc;
layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_uv;
layout(location = 2) flat out int v_inst;
void main() {
   gl_Position = ubo.mvp * (in_pos + vec4(in_inst_offset, 0.0, 0.0));
   gl_PointSize = 4.0;
   v_color = in_color * pc.tint;
   v_uv = in_pos.xy * 0.5 + 0.5;
   v_inst = gl_InstanceIndex + gl_BaseVertexARB;
}
