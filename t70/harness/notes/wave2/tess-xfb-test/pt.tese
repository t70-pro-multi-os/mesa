#version 450
layout(triangles, point_mode) in;
#ifdef XFB
layout(xfb_buffer = 0, xfb_offset = 0, xfb_stride = 20, location = 0) out vec4 o_pos;
layout(xfb_buffer = 0, xfb_offset = 16, location = 1) out int o_patch;
#endif
void main()
{
#if TRI
   vec4 p = gl_TessCoord.x * gl_in[0].gl_Position +
            gl_TessCoord.y * gl_in[1].gl_Position +
            gl_TessCoord.z * gl_in[2].gl_Position;
#else
   vec4 p = mix(gl_in[0].gl_Position, gl_in[1].gl_Position, gl_TessCoord.x) +
            vec4(0.0, 0.1 * gl_TessCoord.y, 0.0, 0.0);
#endif
   gl_Position = p;
#ifdef XFB
   o_pos = p;
   o_patch = gl_PrimitiveID;
#endif
}
