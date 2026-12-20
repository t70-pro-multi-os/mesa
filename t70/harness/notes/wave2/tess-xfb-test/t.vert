#version 450
void main()
{
   vec2 p = vec2(gl_VertexIndex % 3 == 1 ? 0.8 : -0.8,
                 gl_VertexIndex % 3 == 2 ? 0.8 : -0.8);
   gl_Position = vec4(p * (gl_VertexIndex < 3 ? 1.0 : -1.0), 0.5, 1.0);
}
