#version 450
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
// The FPS counter (counter.cpp) and the trophies (trophies.cpp), drawn one to one over the picture: color.xy is where the image's top left corner lies, color.z how far it is faded. Premultiplied alpha.
// aa: 1, 1; in the halves of the 3D picture (vk.cpp) 2 in the direction that is squeezed: then the mean of two texels.
layout(set = 1, binding = 0) uniform sampler2D src;
layout(location = 0) out vec4 o;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy) * aa - ivec2(color.xy); o = texelFetch(src, p, 0);
    if (aa != ivec2(1)) { ivec2 q = p + aa - 1; if (all(lessThan(q, textureSize(src, 0)))) o = (o + texelFetch(src, q, 0)) * 0.5; }
    o *= 1.0 - color.z;
}
