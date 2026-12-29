// The FPS counter (PC SETTINGS > GRAPHICS > FPS COUNTER). The frames' times come from the flips; the panel is drawn on the CPU by a thread of its own, four times a
// second, at the size of the window's picture, and laid over it when the frame is presented: not part of the frame, F9 pictures or the pause screen.
#pragma once
#include "vk.h"

namespace rsx {
void counter_shown(u64 at);                                            // gpu shower: a picture goes to the screen now; from the first one on these are the times that count, not the flips
void counter_present(Present& p);                                      // queue thread, backend_flip: notes the flip, and the panel to draw over it if the counter is on
void wip_present(Present& p);  void hdr_present(Present& p); /* hdr.cpp: last of all */                                           // queue thread, likewise: texts in the logo's lettering, only with KZ_WIP=1 (wip_text.cpp)
extern std::atomic<u32> present_height;                                // vk.cpp: lines of the picture in the window, 0 without a window
}
