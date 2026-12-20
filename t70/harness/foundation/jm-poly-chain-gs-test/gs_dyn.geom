#version 450
layout(triangles) in;
layout(triangle_strip, max_vertices = 12) out;
layout(location = 0) in vec4 v_color[];
layout(location = 0) out vec4 g_color;
layout(set = 0, binding = 0) uniform UBO { int extra; } ubo;
void main() {
   int n = 1 + (gl_PrimitiveIDIn + ubo.extra) % 4;
   for (int k = 0; k < n; k++) {
      for (int i = 0; i < 3; i++) {
         gl_Position = gl_in[i].gl_Position + vec4(0.1 * k, 0, 0, 0);
         g_color = v_color[i];
         EmitVertex();
      }
      if ((k & 1) == 0)
         EndPrimitive();
   }
}
