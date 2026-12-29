# Long frames: where they came from, what was done, how to find the next one (27 December 2026)

The user's log of 27 Dec 2026, 15:33 to 16:06 (4K, effects 2160, shadows 4096, LOD 150, monitor's limit), was read for every frame well above its neighbours.

| Kind | In the log | Cause | Now |
|---|---|---|---|
| **A part of a level is loaded** | 16 frames of 30 ms, one of 65, play standing still for up to 0.65 s | the engine's threads wait for each other with sleeps of 10 to 30 ms, each picked up at the next look; the pieces are unpacked one by one on an SPU | the sleepers are woken (`kz3_load_sleep`), pieces are unpacked on the thread that wants them (`kz3_unpack.cpp`) |
| **A part is announced ("hinted") or loaded** | single frames of 15 to 25 ms | the engine closes the gaps of its texture memory: 1 to 2.8 GB of copies, up to 135 MB in one frame, through pages that Windows makes slow after their protection was changed | video memory has a second view that is never protected; copies go through it (7.5 -> 16.7 GB/s) |
| **A real-time scene (Icy Incursion, Rico after the crash)** | 190 -> 80 fps for 43 s | two shadow maps and the blur's depths take turns in the same video memory, each covering only a part of the other: 6 copies to memory, 5 loads and 5 ms of waiting in every frame | the bytes stay on the card (`common_bytes`, `load(.., around)` in surface.cpp) |
| A shader combination nobody had met | one frame of 21 ms in 33 minutes; 110 others cost 1 to 4 ms on helper threads | a state the prediction (foresee.cpp) did not know | the user's list went into `pipelines_known.bin`, from which it also learns |
| First frame after a loading screen or film | 56 to 149 ms | everything of the new place is drawn for the first time | left: the last picture of the loading screen stays that long |
| Checkpoints | none | | saving: no long frame (4 of 4); going back to one: a frame of 18 to 19 ms |

## Measured (RTX 3080, i7-13700KF, the user's settings)
- Stop of play when a part is loaded: 617 to 650 ms -> 91 to 174 ms; none where the script announced it in time.
- Announcing and loading The Clearing and ISA Base Approach: longest frame 157 -> 13 ms while memory is moved (first announcement 102 -> 13). At the switch itself one frame of 13 to 17 ms remains: the script's own work on the main thread.
- The scene with Rico at 4K: 77 to 93 fps -> 119 to 160; surface loads in the run 8,574 -> 19, copies to memory 10,276 -> 5.
- Steady play costs the same or less: 4K 230.9, 232.4 -> 232.3, 232.1 fps, 1 % low 160, 151 -> 164, 162; 720p 388, 390 -> 400, 402 (compared from the moment the level begins, `build/abalign.sh`: the new build is further on in the scene at the same time after the start, and exeab.sh's last seconds then show another view).
- The picture is the same: of the 184 surfaces of the recordings 176 are equal and 8 are not listed any longer (C1882000, a picture that nobody uses, now marked as taken over; `build/same16.sh` counts these 8 as different from now on), and all of the guest's memory at 73 places in each of four recordings, one of them the scene with Rico (`build/samebytes.py`). That comparison found a fault of the first version before it was installed: the depth of 16 bits that smoke is held against has the size and address of one of the blur's pictures, and the texture lookup preferred that one, which can never fit; the depth then went through guest memory and smoke in the small pass was cut off more coarsely (rsx_tests, "shared, choice").

What is left in such scenes is real work: the first frames after a cut (12 to 15 ms, the engine starts its actors), and effects that fill a 4K picture (10 ms of GPU time for some frames).

**Tried and taken out again:** fetching the window's images ahead, on a thread of its own, and sending the frame's end off before one is there. The recorder does wait for an image, 0.8 ms on average in that scene, but UNCAPPED, where it never waits, has the same frame rate: the card sets the pace. More threads for the big copies: memory is the limit.

## Few or slow processors: the ROG Ally at 15 W (28 December 2026)
The user's report: some long frames and, at 15 W, sound that breaks up on a ROG Ally (Ryzen Z1 Extreme); neither on an RX 6700 XT with a 5800X3D. Imitated here with three or four of the slow cores (`KZ_AFFINITY=F00`, `KZ_CPUS=16`): Windows gives turns by
priority, and the graphics queue's thread (HIGHEST) held a processor just to wait, together with the SPU job threads. The main thread was ready without a processor 54 to 65 % of the time (up to 72 ms), the sound's threads, which hardly work, up to 55 ms. Now:
- The sound's threads (snd_stream_service_thread, StreamManager, AmadeusScheduler, brbDriver, brbClient, Bink Snd), the SPU that makes the sound (SPURS 2010BF80), the graphics interrupts and the vertical blank come before everything else; they need little. The main thread comes before the job threads.
- `pressure.cpp` measures how late an ordinary thread wakes. Late by over 2 ms three times in half a second: the queue and the main thread sleep where they else hold a processor to wait (`cpu_short()`), for 2 s and longer each time it comes back at once. On a PC with processors to spare this never happens.
- A draw that waits for a pipeline another thread has begun lifts that thread until it is there (a wait of 1 ms had become 60).
- The process asks Windows for full clocks and exact timers. Graphics built into the processor: the queue's thread does not hold a processor for as long, which leaves power to the graphics.

| Icy Incursion, the slow cores | before | now |
|---|---|---|
| 4: a frame, sound mixed too late | 17.8 ms, 216 blocks | 13.2 ms, 1 |
| 3 | 28.5 ms, 150 | 19.2 ms, 0 |
| 2 (22 fps, beyond what the port is for) | 55.9 ms, 242 | 45.7 ms, 153 |
| all, 720p and 4K (`build/exeab.sh`) | 360 and 238 fps | 360 and 240 fps |

Not explained: the longest ones in the Ally's log, 150 to 440 ms "for jobs" with little GPU time. Nothing here took that long. The log says more now (below). Never tried on a real Ally.

**The opening films ran slowly at first** (ROG Ally, RX 6700 XT): work made up to keep a card's clock high on loading screens (`warm.cpp`) chose its amount from old GPU times and ran away, up to 2,000 copies a frame, on any card slower than an RTX 3080; it went on into menus and the first seconds of films
(200 to 400 ms of GPU a frame). It measures each amount before the next step now, stops when a film starts, and is off on built-in graphics. A card 4 and 12 times slower (`KZ_WARM_TIMES`): under 3 ms, films at 30 fps from the first second (`build/filmstart.sh`).

Tests: `build/shortab.sh SECONDS "MASK ENV.." "MASK ENV.."` + `build/shortsum.sh ab1 ab2` (two builds or settings side by side, each on its own cores), `build/threadstate.py` (who waits for a processor). The old ways: `KZ_PROMPT=0 KZ_SHORT=0 KZ_MAINPRIO=0 KZ_QOS=0`.
Valid masks on this PC (i7-13700KF without hyper-threading): FF the fast cores, FF00 the slow ones. A mask beyond FFFF fails and limits nothing. `KZ_HITCH`'s own sampling causes long frames: `KZ_HITCH_LIGHT=1`.

## The echo on everything: the ROG Ally again (28 December 2026)
The user's report with zip 7a983328...: gunfire, speech, everything sounds twice, "kinda like a echo". The log: up to 354 of 1,875 blocks of sound in 10 s mixed too late, 8 in a row; no underruns, no wait for a processor.
- **What was heard**: the game plays a ring of 8 blocks (43 ms). A block that is not mixed anew in time sounds again as it was 43 ms ago; with 8 in a row the whole ring is heard twice.
- **Why it was late (our fault, on every PC)**: the sound's mixing runs on one SPU, so on one thread. Its three programs (elf15 voices, elf16 effects, elf19 output) had been translated the slow way: their hand-written loops end in a jump whose
  target `selb` picks (go round again, or return), the recompiler called that unknown, and every round left the function and came back through the table with all registers in memory. Fast PCs hid it. Now such jumps are understood
  (SPU.md, "Jumps chosen by selb"). A block of sound: 500 to 331 us here. The same bytes: 740 recorded jobs from the menu, films, seven sections and BOTZONE.
- **And if a block is late all the same**, it is never heard twice (`audio.cpp`, `sound_gap.h`): it is waited for as long as the device's buffer can spare (about 5 ms; the buffer gets up to 16 ms larger when that was too short, and small again once
  it is quiet), then the last sound goes on, fading out within 27 ms, until the next block is there. A block that is on time is not touched.

| The same section, the sound's SPU slowed down | before | now |
|---|---|---|
| 3.2 times (like the Ally's log) | 98 % busy, 253 of 1,125 blocks late | 57 %, 0 of 2,250 |
| 3.4 times | | 58 %, 0 of 2,625 |
| 4.6 times: blocks heard twice | 101 | 0 |
| Opening film on 4 slow cores: heard twice | 8 | 0 |
| frame rate, 720p and 4K | 362 and 242 fps | 363 and 241 fps |

Not tried on a real Ally. Left out on purpose: the music's decoding beside the mixing (the console gives the sound one SPU) and a core of its own for the sound (cannot be measured here: no two threads per core).
Tests: `KZ_SOUND_TRACE=FILE,SECONDS` + `KZ_SOUND_SLOW=x` with `build/soundrun.sh` and `build/soundtrace.py`; `KZ_AUDIO_DUMP` + `build/echo.py` counts blocks heard twice; `KZ_SOUND_ECHO=1`: as before; `tests/audio` (384 gaps). Paths without spaces.

## The log names the next one
`long frame N: 21.4 ms (usual 6.1); waited .. ms for commands, .. labels, .. jobs, .. post effects, .. GPU; .. moves of .. MB, .. uploads, pipelines .. ms, GPU .. ms; K others not told` (state.cpp, `long_frame`): over 12 ms, 1.7 times the usual, and the next frame short again, at most one line a second. Always on.
- Since 28 December also "the main thread ran .. ms, a thread waited .. ms for a processor": it ran little and a thread waited long: no processor was free. Each minute, on battery-powered PCs and wherever processors were short: "processors: short for .. s of the last minute", the clock, mains or battery. The sound's line: "the game mixed N blocks too late".
- "jobs" or "commands" high: the engine itself was late (its main thread or an SPU job). "GPU" high: drawing. "moves": texture memory. "pipelines": a shader.

## Tools (tests)
- `KZ_HITCH=FILE[,MS]` + `build/hitch.py FILE [TOP] [flip=N]`: what the main thread, the queue and the loader did in each long frame, the queue's waits and what every SPU ran (`..` behind a name: still at it). `KZ_TIMELINE=slow` + `build/tlq.py LOG FRAME`: the same with the GPU's batches.
- `build/cutrun.sh TAG SECONDS`: the scene at the start of Icy Incursion 2, frame rates per 5 s. `build/loadrun.sh TAG LEVEL NODE "STEPS"`: loads parts of a level by script. `build/cphitch.py`: checkpoints. `build/movesum.py`: the moves. `build/luarun.sh LEVEL NODE -- "SCRIPT"`: any script (`gGame:LoadSection`, `HintSection`, `CreateSaveGame`, `LoadSaveGame`).
- `build/samebytes.py CAPTURE FROM TO STEP OLD_ENV [NEW_ENV]`: stops a recording at many draws, both ways, and compares every page of guest memory. Pictures of surfaces alone mislead: they also show old copies nobody reads, and miss what lies between.
- `build/bb.sh`: builds and fails when the build fails, so that no test runs an old program.
- The old ways: `KZ_LOAD_POLL=0`, `KZ_UNPACK=spu` (`=check`: both, compared), `KZ_LOCAL_VIEW=0`, `KZ_TEXEL_WIDTH=0`, `KZ_LOAD_AROUND=0`.
- rsx_tests: "shared, other width", "shared, at random" (600 random steps on seven overlapping surfaces with the engine writing and reading in between, against a model of bytes), "pool moves" (400 overlapping moves with textures read in between).
