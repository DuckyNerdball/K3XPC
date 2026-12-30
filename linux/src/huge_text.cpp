// The program code of the game in large pages (2 MB). The game module has 90 MB of it, of which a frame runs through a few MB; in pages of 4 KB, which the system puts anywhere, the processor's second cache keeps more or less of it by chance.
// The file's pages are replaced by a copy in ordinary memory, for which the system gives large pages when asked. KZ_HUGE_TEXT=0: as loaded (also needed for perf, which finds no names in the copy).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

unsigned char* large_page(size_t n) { // n bytes of memory, a multiple of 2 MB, in large pages if the system has any
    constexpr size_t L = 2 << 20; char* const r = (char*)mmap(nullptr, n + L, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (r == MAP_FAILED) return nullptr; char* const t = (char*)(((uintptr_t)r + L - 1) & ~(L - 1));
    if (t > r) munmap(r, t - r); munmap(t + n, r + L - t); madvise(t, n, MADV_HUGEPAGE); return (unsigned char*)t;
}
size_t huge_text(const void* inside) { // of the program or library that holds this address; what was put into large pages, in bytes
    if (const char* e = getenv("KZ_HUGE_TEXT"); e && *e == '0') return 0;
    struct Part { uintptr_t at, from = 0, to = 0; } p{ (uintptr_t)inside };
    dl_iterate_phdr([](dl_phdr_info* i, size_t, void* q) {
        Part& p = *(Part*)q; bool here = false; for (int k = 0; k < i->dlpi_phnum; k++) if (const auto& h = i->dlpi_phdr[k]; h.p_type == PT_LOAD && p.at - (i->dlpi_addr + h.p_vaddr) < h.p_memsz) here = true;
        if (here) for (int k = 0; k < i->dlpi_phnum; k++) if (const auto& h = i->dlpi_phdr[k]; h.p_type == PT_LOAD && h.p_flags & PF_X) { p.from = i->dlpi_addr + h.p_vaddr; p.to = p.from + h.p_memsz; }
        return here ? 1 : 0; }, &p);
    constexpr size_t L = 2 << 20; const uintptr_t a = (p.from + L - 1) & ~(L - 1), b = p.to & ~(L - 1); if (!p.from || b <= a) return 0; const size_t n = b - a; // the whole large pages of it
    char* const room = (char*)mmap(nullptr, n + L, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (room == MAP_FAILED) return 0; char* const t = (char*)(((uintptr_t)room + L - 1) & ~(L - 1));
    if (madvise(t, n, MADV_HUGEPAGE)) { munmap(room, n + L); return 0; } memcpy(t, (const void*)a, n);
    if (mprotect(t, n, PROT_READ | PROT_EXEC) || mremap(t, n, n, MREMAP_MAYMOVE | MREMAP_FIXED, (void*)a) == MAP_FAILED) { munmap(room, n + L); return 0; } // in one step: other threads may be running in it
    if (t > room) munmap(room, t - room); munmap(t + n, room + L - t); return n;
}
