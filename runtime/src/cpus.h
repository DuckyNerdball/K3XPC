// How many processors the game may use: those of its affinity mask. Every decision about threads asks here.
// Tests: KZ_AFFINITY=hex mask (set at the start, main.cpp) keeps the game on some of them; KZ_CPUS=n says another number than there are; KZ_ECO=1 asks Windows for low clocks (a handheld at 15 W).
#pragma once
unsigned cpu_count();
// The calling thread works for a moment and must do it on time (sound, the display's blanks): it comes before everything else the game does. See runtime.cpp.
void thread_prompt();
// Do the game's threads wait for a processor? Looked at all the time (pressure.cpp). Then nobody may hold one just to wait.
bool cpu_short();
double cpu_late();  // ms: the longest an ordinary thread waited for one since the last time this was asked
