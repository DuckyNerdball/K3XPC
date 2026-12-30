// Internal interface between the runtime's translation units.
#pragma once
#include <kz/ppu_ops.h>
#include <atomic>   // the runtime keeps what ppu_ops.h used to bring along (it now uses compiler built-ins only)
#include <bit>
#include <cmath>
#include <cstring>
#include <string>

#ifndef KZ_GAME_MODULE_FILE
#define KZ_GAME_MODULE_FILE "k2xpc_game.dll" // the module with the game's code; the package's is k3xpc_game.dll (CMakeLists.txt)
#endif

extern u8* g_mem; // 4 GB guest address space

enum : u32 {
    OK = 0, EAGAIN_ = 0x80010001, EINVAL_ = 0x80010002, ENOSYS_ = 0x80010003, ENOMEM_ = 0x80010004, ESRCH_ = 0x80010005,
    ENOENT_ = 0x80010006, EDEADLK_ = 0x80010008, EPERM_ = 0x80010009, EBUSY_ = 0x8001000A, ETIMEDOUT_ = 0x8001000B,
    EFAULT_ = 0x8001000D, EALIGN_ = 0x80010010
};

struct GuestThread {
    PPUContext ctx{};
    u32 id = 0, stack = 0, stack_size = 0, opd = 0;
    u64 arg = 0;
    s32 prio = 1000;
    std::string name;
    void* handle = nullptr;
    u64 exit_code = 0;
    bool joinable = false;
};

[[noreturn]] void kz_fatal(PPUContext* ctx, const char* fmt, ...);
bool guest_mapped(u32 a);                                              // is there memory at this address (asks Windows)
void kz_log(const char* fmt, ...);
void kz_log_flush();                 // waits (5 s at most) until everything told so far is in the file: before a direct write to stderr, and before the process ends itself
[[noreturn]] void kz_end(int code);  // ends the process at once, with the log and all open files written
const char* kz_game_attach(const wchar_t* module);   // game_link.cpp: links the game module (nullptr: linked in) and builds kz_func_table; an error, or nullptr

// memory.  Guest allocations come back zeroed, as lv2 guarantees.
void mem_init();
void mem_commit(u32 addr, u32 size); extern unsigned char* g_video; // the second view of the video memory, or null: runtime.cpp
u32 mem_alloc(u32 size, u32 align);             // 0 when out of memory
bool mem_free(u32 addr);
void mem_info(u32& total, u32& available);
bool mem_charge(s64 bytes);                      // memory obtained outside mem_alloc; false when over budget
// shared memory objects in 0x30000000..0xC0000000, 64 KB granularity; one object may be mapped at several addresses
void* section_create(u32 size);
void section_close(void* s);
bool section_map(void* s, u32 addr, u32 size, bool readonly); // false when the range is taken or outside the area
void section_unmap(u32 addr, u32 size);

// threads
GuestThread* thread_self();
GuestThread* thread_find(u64 id);
GuestThread* thread_new(u32 opd, u64 arg, s32 prio, u32 stack_size, const char* name, bool joinable);
void thread_start(GuestThread* t);
void memory_log(); // what the PC has and what is left
[[noreturn]] void thread_exit(u64 code);
void profile_start();                           // profile.cpp: KZ_PROFILE
void tls_configure(u32 image, u32 filesz, u32 memsz);
u32 tls_create();                               // guest r13 for a new thread

// Waits for a short time with far better precision than Sleep(), whose 1 us lasts 1 to 2 ms. The engine's physics code polls with sleeps of 1 us.
void thread_critical();                                                // the calling thread decides the frame rate: it should run on the fastest cores
void thread_role(char role);                                            // placement.cpp: the calling thread is the main thread (m), graphics queue (q), recorder (r), an SPU job worker (j) or a task worker (e)
void sleep_us(u64 us); void game_sleep(PPUContext& ctx); u64 thread_main_cycles(); void nap_us(u64 us); // nap: always gives the processor away

// Calls a guest function through its descriptor on the current thread.
void guest_call(PPUContext& ctx, u32 opd);

using ImportFn = void (*)(PPUContext& ctx, u8* base);
ImportFn import_lookup(const char* name);       // nullptr when not implemented
const char* import_name(u32 nid);               // nullptr when unidentified
void movie_pause_start();                               // movie_pause.cpp
bool movie_paused();
bool syscall_dispatch(PPUContext& ctx, u8* base, u32 num); // false when not implemented

#include <atomic>
extern std::atomic<int> kz_ab; // tests (KZ_AB_FILE): which of two ways code under test takes
