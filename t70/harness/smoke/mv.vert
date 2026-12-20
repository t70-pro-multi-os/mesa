#version 450
#extension GL_EXT_multiview : require
layout(location = 0) in vec4 in_pos;
layout(location = 0) out vec4 v_color;
void main() {
   gl_Position = in_pos + vec4(float(gl_ViewIndex) * 0.1, 0.0, 0.0, 0.0);
   v_color = vec4(float(gl_ViewIndex), 1.0, 0.0, 1.0);
}
