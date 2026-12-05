#version 450

layout(location = 0) in vec2 pos;
layout(location = 1) in vec4 inst_color;

layout(set = 0, binding = 0) uniform Draw {
   vec4 offset;
   vec4 tint;
} u;

layout(push_constant) uniform Push {
   vec4 offset;
} p;

layout(location = 0) out vec4 color;

void main()
{
   gl_Position = vec4(pos + u.offset.xy + p.offset.xy, 0.0, 1.0);
   color = inst_color * u.tint;
}
