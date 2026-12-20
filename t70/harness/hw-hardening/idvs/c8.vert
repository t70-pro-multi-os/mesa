layout(location = 0) out vec4 a;
layout(location = 1) out vec4 b;
void main() { vec2 p = vec2(float(VID % 2) * 1.2 - 0.6, float(VID / 2) * 1.2 - 0.6); gl_Position = vec4(p, 0.0, 1.0); a = vec4(p, p.x * p.y, p.x + p.y); b = a.wzyx * 2.0; }
