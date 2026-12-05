#version 450

layout(location = 0) in vec4 color;
layout(set = 0, binding = 1) uniform sampler2D tex;
layout(location = 0) out vec4 frag_color;

void main()
{
   frag_color = color * texture(tex, gl_FragCoord.xy / 256.0);
}
