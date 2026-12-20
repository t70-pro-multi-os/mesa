layout(location = 0) out vec4 a;
layout(location = 1) out vec4 b;
layout(location = 2) out vec4 c;
layout(location = 3) out float d;
void main() { vec2 p = vec2(float(VID % 2) * 1.2 - 0.6, float(VID / 2) * 1.2 - 0.6); gl_Position = vec4(p, 0.0, 1.0); a = vec4(p, p.x * p.y, p.x + p.y); b = a.yxwz * 2.0; c = a.zwxy * 3.0; d = p.x - p.y; }
