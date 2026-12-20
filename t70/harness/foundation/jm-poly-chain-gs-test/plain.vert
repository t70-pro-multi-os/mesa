#version 450
layout(location = 0) in vec4 in_pos;
layout(location = 1) in vec2 in_inst;
layout(location = 0) out vec4 g_color;
void main() { gl_Position = in_pos + vec4(in_inst, 0, 0); g_color = vec4(1); }
