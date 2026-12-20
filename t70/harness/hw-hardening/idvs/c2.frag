layout(location = 0) in vec4 v0;
layout(location = 1) in vec2 v1;
layout(location = 2) flat in int v2;
layout(location = 0) out vec4 color;
void main() { color = v0 * vec4(v1, float(v2) * 0.25, 1.0); }
