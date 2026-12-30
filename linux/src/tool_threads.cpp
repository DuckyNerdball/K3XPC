// The four Win32 calls of the SPU recompiler (tools/spurecomp/spu_emit.cpp: threads with a stack of their own size), for ppurecomp on Linux. The game itself has them from winlite.cpp, which would bring SDL and the rest with it.
#include <windows.h>
#include <process.h>
#include <pthread.h>
#include <sched.h>
#include <memory>
struct ToolThread { pthread_t t; unsigned (*f)(void*); void* a; bool joined; };
uintptr_t _beginthreadex(void*, unsigned stack, unsigned (*f)(void*), void* a, unsigned, unsigned*) {
    auto t = std::make_unique<ToolThread>(ToolThread{ {}, f, a, false }); pthread_attr_t at; pthread_attr_init(&at); if (stack) pthread_attr_setstacksize(&at, stack);
    const int bad = pthread_create(&t->t, &at, [](void* p) -> void* { auto* t = (ToolThread*)p; t->f(t->a); return nullptr; }, t.get()); pthread_attr_destroy(&at); return bad ? 0 : (uintptr_t)t.release();
}
DWORD WaitForSingleObject(HANDLE h, DWORD) { auto* t = (ToolThread*)h; if (!t->joined) { pthread_join(t->t, nullptr); t->joined = true; } return WAIT_OBJECT_0; } // INFINITE is all the recompiler asks for
BOOL CloseHandle(HANDLE h) { auto* t = (ToolThread*)h; if (!t->joined) pthread_detach(t->t); delete t; return TRUE; }
BOOL GetProcessAffinityMask(HANDLE, DWORD_PTR* p, DWORD_PTR* s) { cpu_set_t c; CPU_ZERO(&c); sched_getaffinity(0, sizeof c, &c); DWORD_PTR m = 0; for (int i = 0; i < 64; i++) if (CPU_ISSET(i, &c)) m |= 1ull << i; *p = *s = m; return TRUE; }
