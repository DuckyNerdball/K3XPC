#!/bin/sh
# Builds build/post_kz3/gpu_mlaa.exe (tests/post_kz3/gpu_mlaa.cpp) and build/post_kz3/mlaa_gpu.spv (runtime/src/gpu/glsl/mlaa_kz3.comp, the game's shader) with
# clang-cl from env.sh, the Vulkan SDK's headers, vulkan-1.lib and glslc. SHADER=path compiles another shader.
export MSYS_NO_PATHCONV=1; cd "$(dirname "$0")/../.."; . ./env.sh; mkdir -p build/post_kz3
VK=${VULKAN_SDK:-C:/VulkanSDK/1.4.363.0}
"$VK/Bin/glslc.exe" --target-env=vulkan1.1 -O "${SHADER:-runtime/src/gpu/glsl/mlaa_kz3.comp}" -o build/post_kz3/mlaa_gpu.spv || exit 1
if [ ! build/post_kz3/gpu_mlaa.exe -nt tests/post_kz3/gpu_mlaa.cpp ]; then
  clang-cl -std:c++20 -O2 -MT -EHsc -D_CRT_SECURE_NO_WARNINGS -I"$VK/Include" tests/post_kz3/gpu_mlaa.cpp -Febuild/post_kz3/gpu_mlaa.exe -Fobuild/post_kz3/ -link -LIBPATH:"$LIB" -LIBPATH:"$VK/Lib" vulkan-1.lib 2>&1 || exit 1
fi
