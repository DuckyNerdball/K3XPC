// The page CHEATS of PC SETTINGS (cheats.cpp). The switches themselves are settings like all others (port_settings.h, GFX_AMMO on).
#pragma once
#include <string>
class SaveStore; struct PPUContext;
void cheats_soldier(PPUContext& ctx, unsigned char* base, unsigned soldier); // once per game tick for each player on foot (kz3_input.cpp)
bool cheats_playing();                                                  // a level runs or loads: the two unlocks are only offered in the main menu
void cheats_saves(SaveStore& store, const std::string& name);            // the save the game uses
std::string cheats_save_dir(SaveStore& store, const std::string& name); // the folder a save of that name is kept in: the campaign with unlocked missions has one of its own
