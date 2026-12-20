#version 450
layout(location = 0) out vec4 v_color;
void main()
{
   vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0;
   gl_Position = vec4(p, 0.25, 1.0);
   v_color = vec4(p * 0.5 + 0.5, 0.0, 1.0);
   gl_ClipDistance[0] = p.x * 1.0 + p.y + 0.0;
   gl_ClipDistance[1] = p.x * 2.0 + p.y + 0.1;
}
