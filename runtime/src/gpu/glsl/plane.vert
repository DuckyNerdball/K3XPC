#version 450
// depth_test.cpp: planes that hardly change from pixel to pixel, as a wall that faces the camera; the card can keep their depth packed. One for each instance.
void main() {
  vec2 p = vec2(gl_VertexIndex == 1 ? 3.0 : -1.0, gl_VertexIndex == 2 ? 3.0 : -1.0);
  gl_Position = vec4(p, (gl_InstanceIndex < 4 ? 0.9931 : 0.71) + float(gl_InstanceIndex & 3) * 0.00015 * (p.x + p.y), 1.0);
}
