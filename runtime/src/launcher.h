// K3XPC's launcher: the window that opens when the exe starts without arguments (docs/LAUNCHER.md). The player points it at their
// own copy of the game; it shows the version found and the one required, checks the EBOOT, builds the game module on first launch,
// and returns the EBOOT to start.
#pragma once
#include <filesystem>

struct LaunchChoice { bool play = false; std::filesystem::path eboot, user, disc, added, dlc[10]; }; // eboot: update 1.14's; disc: the folder holding PS3_GAME; added: the update's added data decrypted by the player, empty when there is none; dlc: map packs 1 to 3, empty when not there
LaunchChoice launcher_run(bool direct = false); // direct: K3XPC.exe --play (the skip-launcher exe): no window when everything is ready
