#version 450
#extension GL_EXT_multiview : require
layout(location = 0) in vec4 v_color;
layout(location = 0) out vec4 out_color;
void main() {
   out_color = v_color + vec4(0.0, 0.0, float(gl_ViewIndex), 0.0);
}
