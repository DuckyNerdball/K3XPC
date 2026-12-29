# The game's stereoscopic 3D (issue 8), built 29 December 2026

Killzone 3's own 3D as an option, OFF on a first start. Main menu > OPTIONS > SET UP 3D TV: VIEW IN 3D and 3D DEPTH are the game's rows, 3D FORMAT (SIDE BY SIDE, TOP AND BOTTOM; 20 languages) is ours (`port_menu.cpp` k3_3d, `3d_format` in port_settings.txt). The game lets 3D be changed in the main menu only, keeps it in the player's profile and does not allow split-screen co-op with it.

## How
- Screen modes: table 13A59EC, five of 44 bytes: 2 (720p), 5, 4, 0x8B (3D), 0x9B (SimulView; not offered). 6024C asks which exist; `system.cpp` says yes to 2 and 0x8B, `stereo_layout()` is 0 in 2D, 1 side by side, 2 top and bottom.
- The game draws both eyes beside each other in its 1280x720 surfaces (times the resolution) and copies them to one picture of 640x1472: left eye lines 0 to 719, right eye 750 to 1469. So 2D's number of pixels, the geometry twice.
- `gpu/vk.cpp` record() lays the eyes out, `present.twin` = the tall picture; everything of ours over the picture (fps counter, trophy icons and pop-up, pause and loading page) is drawn once for each eye, squeezed (`overlay.frag`). Windows' pointer would be in one eye only: `trophies.cpp` pointer_present draws it into both.
- Picture shape: always 16:9 in 3D; ASPECT RATIO keeps its value for 2D (`shape_now`). In 21:9 the eyes ran into each other.
- Where the eyes meet, the half-size light surface mixes them: a yellow or violet line in the last two of an eye's 640 columns. Those two columns now show the one next to them. Not known whether a PS3 shows the line.
- Setting: byte +119E8 (pointer at 15FD6FC); 4D2014 sets it, 1C9A54 enters, 1C9AB0 leaves. Import cellGcmSetVBlankFrequency. `KZ_STEREO=FILE` (tests, 1 or 0) switches it at any time.

## Tested
Both formats, kept after a restart; 3D page in 20 languages; mouse in the menus and turning; pause menu; HDR; MSAA; fps counter; trophy list and pop-up; opening films (flat, in both eyes); levels 2-3, 3-2, 7-1; a BOTZONE skirmish; co-op (the game's "not available in 3D mode"); 21:9 setting. Renderer tests 611 of 611, no Vulkan validation message.
Speed, RTX 3080, 1440 lines, no limit: 3D 321 fps over 50 s of level 3-2 (another section than 2D's figures). 2D before and after, level 2-3: 720 lines 409 and 414 fps, 1440 lines 335 and 331.

## Not tested
A real 3D screen or headset: depth, eye order and comfort have to be judged by someone who has one. SimulView. AMD and Intel. If the eyes are swapped, 3D glasses and televisions have their own switch; ours has none.

Helpers: `build/stereo.sh`, `build/stereoshot.py`, `build/screenpng.py`, `build/langs3d.sh`. Pictures: `build/stereo/`.
