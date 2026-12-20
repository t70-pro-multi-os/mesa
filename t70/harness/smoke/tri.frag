#version 450
layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in int v_inst;
layout(set = 0, binding = 1) uniform sampler2D tex;
layout(location = 0) out vec4 out_color;
void main() {
   vec4 t = texture(tex, v_uv);
   if (t.a < 0.01 && v_inst > 1000)
      discard;
   out_color = v_color * t;
}
