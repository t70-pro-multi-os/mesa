#version 450
layout(location = 0) in vec2 pos;
layout(location = 1) in float xoff; /* per instance */
void main() {
   gl_Position = vec4(pos.x + xoff, pos.y, 0.0, 1.0);
}
