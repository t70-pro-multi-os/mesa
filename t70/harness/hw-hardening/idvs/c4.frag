layout(location = 0) in mediump vec4 v0;
layout(location = 1) in mediump vec2 v1;
layout(location = 0) out vec4 color;
void main() { color = v0 + vec4(v1, 0.0, 0.0); }
