#!/bin/sh
# Builds build/post_kz3/mlaa_harness.exe (tests/post_kz3/mlaa_harness.cpp) with clang-cl from env.sh, linking a copy of the recompiled MLAA jobs
# (generated/spu/wws30_*, wws31_*) in which calls between functions go through kz_hook_flow (tests/post_kz3/hook.h). generated/ is not changed.
export MSYS_NO_PATHCONV=1; cd "$(dirname "$0")/../.."; . ./env.sh; mkdir -p build/post_kz3/gen
F="-std:c++20 -O2 -MT -march=x86-64-v3 -clang:-ffp-contract=off -fno-strict-aliasing -EHs-c- -GR- -GS- -Wno-unused-label -Wno-unused-variable -Wno-deprecated-declarations -clang:-frounding-math -clang:-fdenormal-fp-math=preserve-sign -clang:-fno-math-errno -Iruntime/include -Itests/post_kz3"
for s in wws30_00 wws30_01 wws30_table wws31_00 wws31_table; do
  if [ ! build/post_kz3/$s.obj -nt generated/spu/$s.cpp ] || [ ! build/post_kz3/$s.obj -nt tests/post_kz3/hook.h ]; then
    { echo '#include "hook.h"'; sed 's/spu_call_flow(c, ls, &f_/kz_hook_flow(c, ls, \&f_/g' generated/spu/$s.cpp; } > build/post_kz3/gen/$s.cpp
    clang-cl $F -Igenerated/spu -c build/post_kz3/gen/$s.cpp -Fobuild/post_kz3/$s.obj || exit 1
  fi
done
clang-cl $F tests/post_kz3/mlaa_harness.cpp build/post_kz3/wws3*.obj -Febuild/post_kz3/mlaa_harness.exe -Fobuild/post_kz3/ -link -LIBPATH:"$LIB" 2>&1
