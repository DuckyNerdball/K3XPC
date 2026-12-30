#version 450
// SATURATION (hdr.cpp, hdr_present): the picture as it goes to the screen, scaled as the blit it stands in for would, its colours stronger or weaker. at, size: where it lies on the screen; src: the part of the image, in its
// pixels, from where and how far (less than nothing: mirrored); how.x: 1 leaves the colours as they are, 0 is grey. The brightness (BT.709) stays. how.y: 1 hands alpha on (HDR: how far the HUD covers the scene).
layout(push_constant) uniform P { ivec2 at; ivec2 size; vec4 src; vec4 how; };
layout(set = 1, binding = 0) uniform sampler2D image;
layout(location = 0) out vec4 o;
void main() {
  vec2 p = src.xy + (gl_FragCoord.xy - vec2(at)) / vec2(size) * src.zw, lo = min(src.xy, src.xy + src.zw), hi = max(src.xy, src.xy + src.zw);
  vec4 t = textureLod(image, clamp(p, lo + 0.5, hi - 0.5) / vec2(textureSize(image, 0)), 0.0); vec3 c = t.rgb;
  float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
  vec3 d = (c - y) * how.x; // a colour the screen cannot show is not cut off channel by channel, which would change its hue and brightness, but taken only as far as it goes
  vec3 room = mix(vec3(1.0 - y), vec3(y), lessThan(d, vec3(0.0))) / max(abs(d), vec3(1e-6));
  o = vec4(y + d * min(1.0, min(room.x, min(room.y, room.z))), how.y != 0.0 ? t.a : 1.0);
}
