// LEFT STICK DEADZONE and RIGHT STICK DEADZONE. The engine has one dead zone of its own for walking and for looking: a stick pushed by less than 13.3 % of its way does nothing (4DD428 and 4DDA48; +C of the constants at 4DD408 and 4DDA30). That is for a controller with the DualShock 3's better sticks
// (capability bit 8 of cellPadGetInfo2, joystick +198), as this port says every one is; the Sixaxis had 29 % (+8). It stays; what the player chooses
// changes the stick's place before the engine and the menus see it: below the chosen part it stands in the middle, there it steps to where the engine begins, and a full push stays a full push.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

inline void stick_zone(uint8_t& x, uint8_t& y, int percent) { // the axes of one stick, 0 to 255, 128 the middle. percent 0: as it is
    if (!percent) return; constexpr float ENGINE = .145f; // a little over its .1333: an axis has only 127 steps to a side
    const float dx = (x - 128) / 127.f, dy = (y - 128) / 127.f, length = std::sqrt(dx * dx + dy * dy), zone = percent / 100.f; if (length <= zone) { x = y = 128; return; } if (length >= 1) return; // the corners of a stick reach further than a full push
    const float k = (ENGINE + (1 - ENGINE) * (length - zone) / (1 - zone)) / length; auto put = [&](float d) { return (uint8_t)std::clamp((int)std::lround(128 + d * k * 127), 0, 255); }; x = put(dx); y = put(dy);
}
