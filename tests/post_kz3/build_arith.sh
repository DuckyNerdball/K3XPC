#!/bin/sh
# Builds and runs build/post_kz3/gpu_arith.exe (tests/post_kz3/gpu_arith.cpp): the short forms of MLAA's arithmetic against the general ones, for every input. `quick` as an argument: a 256th of the pairs.
# The shader under test is made here from the functions between ARITH-BEGIN and ARITH-END of runtime/src/gpu/glsl/mlaa_kz3.comp.
export MSYS_NO_PATHCONV=1; cd "$(dirname "$0")/../.."; . ./env.sh; mkdir -p build/post_kz3
VK=${VULKAN_SDK:-C:/VulkanSDK/1.4.363.0}
{ cat <<'HEAD'
#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer Out { uint differ; uint first[7]; };
layout(push_constant) uniform P { uint mode, a0, b0; } pc;
HEAD
sed -n '/ARITH-BEGIN/,/ARITH-END/p' runtime/src/gpu/glsl/mlaa_kz3.comp
cat <<'TAIL'
void note(uint a, uint b, int x, int y) { if (x != y && atomicAdd(differ, 1u) == 0u) { first[0] = a; first[1] = b; first[2] = uint(x); first[3] = uint(y); } }
void main() {
    uint t = gl_GlobalInvocationID.x;
    for (uint i = 0u; i < 1024u; i++) {
        if (pc.mode == 0u) { uint d = pc.a0 + t, n = pc.b0 + i; if (d != 0u && n != 0u) note(n, d, height16_short(n, d), height16_general(int(n) * 256, int(d) * 256)); }
        else if (pc.mode == 1u) { int L = int(pc.b0 + i); if (L >= 1 && L <= 16385) { uint r = recip_est(L); note(t, uint(L), int(slope16_of(t, L, r)), int(slope16_general(t, r))); } }
        else if (pc.mode == 2u) { int num = int(pc.a0 + t) - 32768, den = int(pc.b0 + i) - 512; note(uint(num), uint(den), height16(num, den), height16_general(num, den)); }
        else { int num = (int(pc.a0 + t) - 32768) * 256, den = (int(pc.b0 + i) - 512) * 256; note(uint(num), uint(den), height16(num, den), height16_general(num, den)); }
    }
}
TAIL
} > build/post_kz3/arith_test.comp
"$VK/Bin/glslc.exe" --target-env=vulkan1.1 -O build/post_kz3/arith_test.comp -o build/post_kz3/arith_test.spv || exit 1
if [ ! build/post_kz3/gpu_arith.exe -nt tests/post_kz3/gpu_arith.cpp ]; then
  clang-cl -std:c++20 -O2 -MT -EHsc -D_CRT_SECURE_NO_WARNINGS -I"$VK/Include" tests/post_kz3/gpu_arith.cpp -Febuild/post_kz3/gpu_arith.exe -Fobuild/post_kz3/ -link -LIBPATH:"$LIB" -LIBPATH:"$VK/Lib" vulkan-1.lib 2>&1 || exit 1
fi
./build/post_kz3/gpu_arith.exe build/post_kz3/arith_test.spv "$@"
