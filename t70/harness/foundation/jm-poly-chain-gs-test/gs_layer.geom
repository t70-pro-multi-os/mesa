#version 450
layout(points) in;
layout(line_strip, max_vertices = 4) out;
layout(location = 0) in vec4 v_color[];
layout(location = 0) out vec4 g_color;
void main() {
   for (int l = 0; l < 2; l++) {
      gl_Layer = l;
      gl_Position = gl_in[0].gl_Position;
      g_color = v_color[0];
      EmitVertex();
      gl_Layer = l;
      gl_Position = gl_in[0].gl_Position + vec4(0.2, 0.2, 0, 0);
      g_color = v_color[0];
      EmitVertex();
      EndPrimitive();
   }
}
