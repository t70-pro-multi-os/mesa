#version 450
#extension GL_ARB_shader_draw_parameters : require
layout(location = 0) in vec4 in_pos;
layout(location = 1) in vec2 in_inst; /* per-instance */
layout(location = 0) out vec4 v_color;
layout(push_constant) uniform PC { vec4 tint; } pc;
void main() {
   gl_Position = in_pos + vec4(in_inst, 0.0, 0.0);
   v_color = vec4(gl_VertexIndex, gl_InstanceIndex, gl_BaseInstanceARB, gl_DrawIDARB) * pc.tint;
}
