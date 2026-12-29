// The comparison at the start of functions that take tables in the program's data for constants (tools/spurecomp/spurecomp.py, guards).
#pragma once
#include "spu_ops.h"
namespace kz::spu {
SPUOP V differs(const uint8_t* ls, uint32_t a, V k) { return _mm_xor_si128(_mm_load_si128((const V*)(ls + a)), rev(k)); } // zero where the 16 bytes at a are those of k
SPUOP bool all_zero(V d) { return _mm_testz_si128(d, d); }
}
