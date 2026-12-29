#!/bin/sh
# Builds build/post_kz3/gpu_post.exe (tests/post_kz3/gpu_post.cpp) and the SPIR-V of the two shaders (post_fx.spv, mlaa_kz3.spv) with clang-cl from env.sh,
# the Vulkan SDK's headers, vulkan-1.lib and glslc. Run from anywhere: gpu_post is started from the port folder (it reads build/post_kz3/modules.txt).
export MSYS_NO_PATHCONV=1; cd "$(dirname "$0")/../.."; . ./env.sh; mkdir -p build/post_kz3
VK=${VULKAN_SDK:-C:/VulkanSDK/1.4.363.0}
"$VK/Bin/glslc.exe" --target-env=vulkan1.1 -O runtime/src/gpu/glsl/post_kz3_fx.comp -o build/post_kz3/post_fx.spv || exit 1
"$VK/Bin/glslc.exe" --target-env=vulkan1.1 -O runtime/src/gpu/glsl/mlaa_kz3.comp -o build/post_kz3/mlaa_kz3.spv || exit 1
if [ ! build/post_kz3/gpu_post.exe -nt tests/post_kz3/gpu_post.cpp ] || [ ! build/post_kz3/gpu_post.exe -nt runtime/src/gpu/post_kz3_plan.h ]; then
  clang-cl -std:c++20 -O2 -MT -EHsc -D_CRT_SECURE_NO_WARNINGS -I"$VK/Include" tests/post_kz3/gpu_post.cpp -Febuild/post_kz3/gpu_post.exe -Fobuild/post_kz3/ -link -LIBPATH:"$VK/Lib" vulkan-1.lib 2>&1 || exit 1
fi
