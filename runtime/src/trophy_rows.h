// The rows of the page ALL TROPHIES: port_menu.cpp writes them into the page, kz3_cursor.cpp sees where they stand, gpu/trophies.cpp lays the icons over them.
#pragma once
#include <vector>
constexpr int TROPHY_ICON = 70, TROPHY_LIST = 997;                     // the size of an icon and the width of the list, by which it is known (no other has it). In the menus' picture of 1280x720
struct TrophyRow { int index; float x, y, cx0, cy0, cx1, cy1, alpha; };  // of its icon, in the same measure, and what cuts it off
void trophy_rows_set(const std::vector<TrophyRow>& rows);              // those of the frame just laid out
void trophy_rows_prepare();                                            // the main menu opens: have the icons ready
