#!/bin/sh
# For the Steam Deck: gpu_post as a Linux program and the SPIR-V of the effects with the card's own arithmetic (docs/POST_KZ3.md, "With the card's own arithmetic") in build/post_kz3/native. Wants a finished Linux build
# (linux/ninja.py, target build/linux/post_tests), whose flags and libraries it takes. Copy the folder and captures to the Deck and start there, from a folder that has build/post_kz3/modules.txt:
#   NATIVE=1 GPU_POST_DUMP=DIR ./gpu_post fx_native.spv mlaa.spv CAPTURE.bin ..   and the same with fx.spv and without NATIVE; the two dumps must be the same byte for byte.
export MSYS_NO_PATHCONV=1; cd "$(dirname "$0")/../.."; . ./env.sh; . linux/tc.sh; O=build/post_kz3/native; mkdir -p $O; VK=${VULKAN_SDK:-C:/VulkanSDK/1.4.363.0}; G=runtime/src/gpu/glsl
"$VK/Bin/glslc.exe" --target-env=vulkan1.1 -O -DNATIVE $G/post_kz3_fx.comp -o $O/fx_native.spv && "$VK/Bin/glslc.exe" --target-env=vulkan1.1 -O $G/post_kz3_fx.comp -o $O/fx.spv && "$VK/Bin/glslc.exe" --target-env=vulkan1.1 -O $G/mlaa_kz3.comp -o $O/mlaa.spv || exit 1
python -B - "$O" <<'P'
import re, subprocess, sys
o = sys.argv[1]; n = open('build/linux/build.ninja', encoding='utf-8').read(); cf = re.search(r'^cf = (.*)$', n, re.M).group(1); a = re.search(r'^build build/linux/post_tests:.*\n  args = (.*)$', n, re.M).group(1)
if subprocess.run('clang++ ' + cf + ' -c tests/post_kz3/gpu_post.cpp -o ' + o + '/gpu_post.o', shell=True).returncode: sys.exit(1)
k = [x for x in re.sub(r'build/linux/obj/\S+\.o', ' ', a).split() if 'winlite' not in x and 'ffh264' not in x]; k.insert([i for i, x in enumerate(k) if x.endswith('crtbegin.o')][0] + 1, o + '/gpu_post.o')
open(o + '/gpu_post.rsp', 'w').write(' '.join(k)); sys.exit(subprocess.run(['ld.lld.exe', '@' + o + '/gpu_post.rsp', '-o', o + '/gpu_post']).returncode)
P
