void main() { vec2 p = vec2(float(VID % 2) * 1.2 - 0.6, float(VID / 2) * 1.2 - 0.6); gl_Position = vec4(p, 0.0, 1.0); gl_PointSize = 7.0; }
