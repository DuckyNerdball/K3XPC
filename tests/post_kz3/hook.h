// Test only (tests/post_kz3/build.sh): the harness' copy of the recompiled MLAA jobs calls their functions through this, to log and snapshot them.
#pragma once
#include "kz/spu_ops.h"
namespace kz { uint32_t kz_hook_flow(SpuContext& c, uint8_t* ls, SpuFn f, uint32_t pc, uint32_t ret); }
