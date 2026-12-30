// Read before every file of the game module on Linux (-include): what the headers in runtime/include say in Microsoft's words. Those headers stay as they are,
// because the Windows launcher builds the game code again whenever one of them changes.
#pragma once
#define KZ_DECLSPEC_noinline __attribute__((noinline))
#define KZ_DECLSPEC_dllimport
#define KZ_DECLSPEC_dllexport __attribute__((visibility("default")))
#define KZ_DECLSPEC_thread __thread
#define __declspec(what) KZ_DECLSPEC_##what
// Two functions have it, ext_fma and rsqrt_steps, the long way of a float operation that is rarely taken but could be at every one of them. Windows' convention keeps ten vector registers for the caller, Linux' none, so that
// everything a translated function has in registers would have to be written away around each of those calls: here they keep all.
#ifdef KZ_RARE_KEEPS_ALL
#define __vectorcall __attribute__((preserve_all))
#else
#define __vectorcall
#endif
#define __cdecl
#define __stdcall
// The transfers of more than 1 KB, whose size is not known here, go through the runtime (linux/src/block_copy.cpp)
extern "C" void* kz_block_copy(void* to, const void* from, __SIZE_TYPE__ n);
#define __builtin_memcpy(d, s, n) (__builtin_constant_p(n) ? __builtin_memcpy(d, s, n) : kz_block_copy(d, s, n))
#define __forceinline inline __attribute__((always_inline))
