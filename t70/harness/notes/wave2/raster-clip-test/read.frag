#version 450
layout(location = 0) in vec4 v_color;
layout(location = 0) out vec4 color;
in float gl_ClipDistance[2];
void main() { color = v_color * gl_ClipDistance[1]; }
