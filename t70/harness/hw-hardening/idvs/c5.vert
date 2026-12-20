layout(location = 0) out vec4 v0;
void main() { vec2 p = vec2(float(VID % 2) * 1.2 - 0.6, float(VID / 2) * 1.2 - 0.6); gl_Position = vec4(p, 0.0, 1.0); gl_PointSize = 4.0; v0 = vec4(p, p.x * p.y, p.x + p.y); }
