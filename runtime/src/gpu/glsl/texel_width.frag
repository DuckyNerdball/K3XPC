#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
// The same bytes as texels of another width: a texel of 4 bytes (a, r, g, b in the guest's order) is two of 2 bytes beside each other, and the other way round. One sample each.
// flags 1: the texel of 4 bytes is one number (R32F) instead of four parts.
// aa: where the part begins in src, less where it begins in the target, in columns of 2 bytes and in rows; bit: 1 = the target has 2 bytes a texel, 2 = it has 4
// color: guest texels per texel of the target's image, texels of the source's image per guest texel (1 at the console's resolution, where this is exact)
layout(set = 1, binding = 0) uniform sampler2D src;
layout(location = 0) out vec4 o;
vec4 at(ivec2 g) { return texelFetch(src, min(ivec2((vec2(g) + 0.5) * color.zw), textureSize(src, 0) - 1), 0); }
void main() {
  if ((flags & 1) != 0) {
    ivec2 q = ivec2(gl_FragCoord.xy * color.xy);
    if (bit == 1) { ivec2 c = q + aa; uint v = floatBitsToUint(at(ivec2(c.x >> 1, c.y)).r); o = vec4(float((c.x & 1) == 0 ? v >> 16 : v & 65535u) / 65535.0); }
    else { ivec2 c = ivec2(q.x * 2, q.y) + aa; o = vec4(uintBitsToFloat(uint(round(at(c).r * 65535.0)) << 16 | uint(round(at(c + ivec2(1, 0)).r * 65535.0)))); }
    return;
  }
  ivec2 q = ivec2(gl_FragCoord.xy * color.xy);
  if (bit == 1) { ivec2 c = q + aa; uvec4 b = uvec4(round(at(ivec2(c.x >> 1, c.y)) * 255.0)); o = vec4(float((c.x & 1) == 0 ? b.a << 8 | b.r : b.g << 8 | b.b) / 65535.0); }
  else { ivec2 c = ivec2(q.x * 2, q.y) + aa; uint h = uint(round(at(c).r * 65535.0)), l = uint(round(at(c + ivec2(1, 0)).r * 65535.0)); o = vec4(float(h & 255u), float(l >> 8), float(l & 255u), float(h >> 8)) / 255.0; }
}
