layout(location = 0) in vec4 a;
layout(location = 1) in vec4 b;
layout(location = 2) in vec4 c;
layout(location = 3) in float d;
layout(location = 0) out vec4 color;
void main() { color = a + b * c + vec4(d); }
