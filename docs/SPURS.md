# SPU threads and cellSpurs

Everything here was read out of the v1.00 code (recompiled SPU library code, the PPU half of the job manager, its debug strings) and then
run. "Not verified" is said where it applies.

| File | What |
|---|---|
| `runtime/include/kz/reservation.h` | reservations shared by PPU and SPU |
| `runtime/src/spu.h`, `spu.cpp` | one SPU: channels, MFC, events, mailboxes |
| `runtime/src/spurs.h`, `spurs.cpp` | SPURS kernel, scheduling, taskset policy, library functions |
| `runtime/src/spurs_sync.cpp` | PPU side of event flags and lock-free queues |
| `tests/spurs/run.sh [test]` | build and run the tests |
| `tests/spurs/mutate.py` | puts 13 deliberate errors into the runtime and expects the tests to notice |

## Decision: the original job manager runs, the kernel and the taskset policy are native
- **WWS job manager (policy0): recompiled original**, on a SPURS kernel context that we provide. It is the only policy module that the game
  adds as a workload. It is 2,900 instructions of hand-scheduled code with a command language, buffer sharing between jobs and
  a queue protocol in guest memory whose other half is recompiled engine code. A rewrite would have to reproduce all of that, including
  details that only show up as wrong pictures. It costs 0.3 us per small job including the PPU side, so there is nothing to gain either.
- The stated obstacle was interrupts "at any point while a job runs". In fact the module enables only one event, list stall-and-notify, and
  uses it as "everything I queued before this is done". Jobs bracket each group of MFC commands with `bid`/`bie`, so every critical section ends in a place where
  translated code can take an interrupt with all registers known. The handler saves what it uses, so it runs there as a nested program.
  DMA is synchronous here, so a late interrupt only means that the next job's data is fetched later, not that anything waits.
- **SPURS kernel and taskset policy: native.** Their code is in Sony's library, not in the executable. Only the structures and
  local store fields that game code touches are reproduced.
- **Job chains are not implemented**: the seven `cellSpurs*JobChain*` imports still stop the program by name. The one user is Speex voice
  chat (0x75E734: create, run, join in one function).

## Reservations
Every 128-byte line hashes to a 32-bit version word (65,536 of them). `lwarx`, `ldarx` and GETLLAR remember the version and the value; `stwcx.`,
`stdcx.` and PUTLLC lock the version word, which fails if it changed, compare memory with the remembered value, store, and
release it with the next version. Readers never write. There is no lock shared by unrelated lines.

- The version catches every conditional store to the line, including A-B-A, which a plain compare-and-swap does not.
- The comparison catches plain stores and DMA. PUTLLC compares all 128 bytes.
- PUTLLC writes only the 16-byte parts it changes, each with one compare-and-swap. If a plain PPU store lands between the comparison and the write, the store is
  treated as later than the PUTLLC and stays. Plain stores next to the changed words are never touched.
- Sleeping: a waiter sets a bit in the version word and sleeps on it (`WaitOnAddress`); the next conditional store wakes it.
- **Native code that does an atomic operation on memory an SPU may reserve must use `guest_cas32` or `line_update` (spu.h)**, otherwise
  a PUTLLC can succeed against it. `cellSyncMutex*` was changed for this.

Known races and differences, all from plain stores not being tracked:
1. A plain store that puts back the value that was there is not noticed (A-B-A with plain stores only).
2. A PUTLLC becomes visible to plain PPU loads in steps of 16 bytes, in ascending order. On the console the line changes at once. SPU reads (GETLLAR) and
   `lwarx` loops are not affected. The steps used to be 8 bytes, which was a real bug: the engine reads the 16-byte progress record of a job list entry by entry
   (0x3BD660), saw "job taken" without "SPU 3 is working on it", and freed the data of running animation jobs. Level loads crashed in half of the runs. Test: `handover`.
3. If a plain store and a PUTLLC change the same 32-bit word at the same moment, they are merged by halfword.
4. Lines that share a version word can make a conditional store fail for no reason. Both architectures allow that.
5. A plain store or DMA does not wake a sleeper. It is seen within 1 to 2 ms, by polling.

## SPU threads
- DMA happens inside the command. A tag group is complete unless one of its lists has stalled. Fenced, barriered and list commands behind a
  stalled list of the same tag are held back until channel 26 acknowledges it.
- Events: lock-line loss (0x400), list stall (2), decrementer (0x20), tag status (1, never raised). `rdch 0` spins for some 50 us, then sleeps.
  A GETLLAR loop on an unchanged line slows down after 64 rounds and sleeps in 1 ms steps after 1,024.
- The decrementer counts at 79.8 MHz, from the same clock as the PPU timebase.
- Mailboxes 28/30/29 carry `sys_spu_thread_send_event` (value below 0x40000000, answered in channel 29) and `throw_event` (0x40000000 and up, no
  answer): port in bits 24-29, data in bits 0-23 and in mailbox 28. Event flag requests (0x80000000 and up) are refused.
- PPU code can use system calls 181, 182 and 190 (write/read local store, write mailbox) on SPURS threads, which is how the engine's SPU printf
  service works. That service has not been run.
- Halts, `stopd`, bad DMA, unknown commands and channels, and access faults stop the program with the SPU program, address and, for
  assertion functions, the text in `$3`.
- `wrch 69` (elf08) does nothing. `KZ_SPU_LOG=1` logs every job and task.
- `KZ_JOB_TRACE=FILE`: when FILE is created, the next `KZ_JOB_TRACE_FLIPS` (3) flips of every job manager SPU are written to FILE.log: each job (flip, SPU,
  workload, module, its context and user data) and every transfer of the job manager and its jobs, with an FNV-1a hash of the data and its first 0x400 bytes
  (about 190 MB a flip in Killzone 3's first level). FILE is renamed FILE.done; creating it again records again. Transfers before a job's `J` line are the
  job manager's loads for that job. Killzone 3's job names are in "What the jobs are (Killzone 3)".

## Kernel
One host thread per virtual SPU: 5 + 1 as the engine asks for, created when an instance gets its first workload. SPU numbers, counts and
contention mean what they mean on the console.

Guest structure `CellSpurs` (4 KB), only what code outside the library uses:

| Offset | Contents | Used by |
|---|---|---|
| 0x00 | u8 ready count[16] | policy0 and several jobs exchange their own byte with GETLLAR/PUTLLC |
| 0x70 | u16 signals, bit 15 = workload 0 | SPU code that wakes a task |
| 0x72 | u8 message to the system service, 0xFF = look at workload states | spursjob |
| 0x80 | u8 state[16]: 0 free, 1 preparing, 2 runnable, 3 shutting down, 4 removable | spursjob |
| 0xB0 | enabled workloads, bit 31 = workload 0 | spursjob |
| 0xB00 | 32 bytes per workload: u64 module, u64 argument, u32 size, u8 unique id, 3 pad, u8 priority[8] | event flag code (argument = taskset) |

Local store handed to a policy module or task: 0x1C0 {u64 spurs, u32 SPU number, u32 DMA tag 31}; 0x1D0 {u64 module, u32 unique id, u32 workload};
0x1E0 {u32 exit function, u32 select function, u8 module id[2]}: "TK" while tasks run, else 0. Killzone 3's task library (elf14 8EF0) refuses to wait
(PERM) without "TK", and also without a context save area whose LS pattern covers the stack (STAT). Module at 0xA00, entry 0xA10, `$3` = 0x100, `$4` = u64 argument. Select with `$3` = 1 returns the
workload this SPU should run; a different one means "finish and exit". policy0 asks every 154 us and between jobs.

Scheduling, under a lock per instance:
- A policy module wants another SPU while its ready count is above its contention, or when it is signalled. With
  `cellSpursRequestIdleSpu` (the engine asks for 7) it may also use SPUs that nobody else needs, as long as its ready count is not 0.
- A taskset wants as many SPUs as it has runnable tasks, up to its maximum contention.
- Real demand first, then priority (1 highest, 15 lowest, 0 never), then the workload with the fewest SPUs, then round robin.
- At a poll an SPU leaves for a higher priority, or for a workload of equal priority that has at least two SPUs less.
- Idle workers spin about 10 us, then sleep. A ready count going up wakes all sleepers, anything else wakes one, which wakes the next if there is more work.
- **Contention is raised before a module starts and lowered after it left**, because the engine takes "ready count 0, then contention 0" as "all jobs are done".
- **A list that others feed is only done when they are**: `cellSpursGetWorkloadInfo` reports contention 1 while a job list or task that has added jobs to this list still runs, because the engine empties the list after that answer (`list_open`; `KZ_FEED_WAIT=0` switches it off). Seen: jm_particles adds to jm_gfx and jm_partcl_ray.

### Threads (measured on Corinth Sands, docs/STATUS.md)
The frame waits for one chain: draw commands, GPU, post effect jobs, flip. Beside it runs the engine's work for the next frame, which has to be ready when the queue gets there. On the console both share the SPUs.
- **Six SPUs instead of five** with 8 or more logical processors (5 with 6 or 7, 4 below). The engine's priority tables have entries for 6. Seven make the game hang while loading.
- **Post effects first**: `jm_post` runs at priority 1 instead of 8 (`KZ_POST_FIRST=0`: as the engine wants it). The other jobs belong to the next frame.
- **The sixth SPU** needs what the engine prepares once per SPU. So far one thing was found: the EDGE animation library keeps poses that do not fit into local store in main memory, 32 KB per SPU, and wws24 finds its area by the SPU number (table {size, address} at
  the start of the library's context, read at 0CC78). The engine sets up 5 (sub_35000), SPU 5 had {0, 0}. Nothing noticed until a blend needed more poses than fit, which is three for the exoskeleton's large skeleton: check at 0D680, every time. `spurs.cpp` now lets the
  two calls of the library (391F68, 3920E8) prepare 6, which is the most it takes. `KZ_SPUS=5` is the quick test whether a stop has to do with the sixth SPU.
- **Task workers**: up to six more threads (logical processors - 8; `KZ_TASK_WORKERS=n`) take all tasksets and the workloads `jm_havok` (ray casts, 8 ms per frame) and `jm_gfx` (skinning, particle geometry, light probes, 11 ms).
  Tasks run for a millisecond and more without giving way. A workload belongs to one group of workers only, because the job manager wants SPU numbers that are unique within a workload. Tasks use no SPU
  number; of the job modules moved, none reads it from its context (checked in the code: wws00, 01, 04, 05, 23). The animation jobs (wws24) do, so `jm_anim` must stay; the particle jobs (wws02, 03) were not settled and stay too.
- Idle workers spin for a few us, then sleep. Longer was slower. So was every attempt to place threads: keeping these on the fast cores, moving the others to the slow ones, raising their priority.
- A DMA transfer into a line that an SPU sleeps on wakes it. The memory fence this needs is paid by the sleeper (`FlushProcessWriteBuffers`), not by every transfer.

`KZ_STACKS=n` also lists what every virtual SPU runs (program, $0, $1, $3 as of the last function boundary, the line it spins on). Tools: `KZ_JOBSTATS=1` logs the time per job module and frame; `KZ_TIMELINE=flip` with `KZ_TIMELINE_FRAMES=n` records jobs, waits and GPU batches; `KZ_PROFILE_JOBS=1` and `KZ_PROFILE_PC=name` refine `KZ_PROFILE`; `KZ_SLOW=ms` logs what the
renderer did in slow frames; `KZ_FRAMES=file` writes the time of every flip; `KZ_FPS=240` measures without a limit.

## WWS job manager
The engine's names for the steps are in its trace strings (0xC1ACxx): reserve buffer set, use buffer, run job, store, free.

Workload data (128 bytes, then the job arrays); `kind` is 0 to 3, jobs use 3:

| Offset | Contents |
|---|---|
| 0x00 | policy module, its size, active kind, log2-like number of entries - 1, 16 bytes name |
| 0x20 + 4 * kind | number of entries |
| 0x30 + 4 * kind | address of the array |
| 0x40 + 16 * kind | u16 jobs announced by the PPU (written with `lwarx/stwcx.`), u16[7] progress of SPU 0 to 6, 0xFFFF = never took part |

1. The PPU writes a job entry with `ldarx/stdcx.` into the first free slot, raises the announced index, then calls `cellSpursReadyCountStore`.
   Entry: u4 kind, u12 length of the command list, u16 repeat count, u32 address of the command list.
2. An SPU reserves the workload line, takes the next entry, records its progress and fetches the command list.
3. When the list is empty it sets its ready count to 0, looks at the queue once more, restores the old count if something arrived in between, and otherwise
   finishes its jobs and exits.

Commands are 8 bytes; bits 41-43 hold the type:

| Type | Meaning | Fields |
|---|---|---|
| 1 | reserve buffer set | set 37-40, first 1 KB page of local store 24-31 (animation job: 0x10 code, 0x59 list header, 0x5B skeleton, 0x62 work), size of a buffer in KB 16-23, number of buffers 8-14 |
| 2 | use buffer: DMA into or out of a buffer | set 37-40, buffer 32-36, EA 4-31, size / 16 in 50-63, 47 input, 46 the EA is a transfer list of {size, EA} pairs, 45 kept: not loaded when the job before on this SPU named the same EA and size (for a transfer list its own address, whatever it names: STATUS.md, 19 December 2026), 44 not followed |
| 3 | release buffer sets | mask in the low word |
| 4 | one word kept with the job; its use was not followed | low word |
| 5 | run the job: set 37-40, buffer 32-36 hold the code | user data follows, 16-byte aligned |

A module is loaded at a 1 KB page; local store 0x1320 holds its address while it runs. `$3` points to the job context at 0x1330: +0 SPU number, +0x20
user data, +0x30 the job functions (0x1750 ff.), of which +0x3C allocates and +0x40 frees a DMA tag. Unused tags and buffers let the next
job load while one runs.

### What the jobs are (Killzone 2)
From the code references the engine registers (image, transferred size, name). This settles the names left open in SPU.md:

| | | | |
|---|---|---|---|
| wws00 Gfx.DecalUpdate | wws01 Gfx.Particles.VertexJob | wws02 Gfx.Particles.UpdateJob | wws03 Gfx.Particles.ManagerJob |
| wws04 Physics.Raycast | wws05 Gfx.LightProbes | wws06 Gfx.Post.Zero | wws07 Gfx.Post.GrainWeight |
| wws08 Gfx.Post.Downsample | wws09 Gfx.Post.Upsample | wws10 Gfx.Post.Add | wws11 Gfx.Post.Modulate |
| wws12 Gfx.Post.Blend | wws13 Gfx.Post.HBlur | wws14 Gfx.Post.VBlur | wws15 Gfx.Post.BloomCapture |
| wws16 Gfx.Post.BloomIntegrate | wws17 Gfx.Post.ILR | wws18 Gfx.Post.Vignette | wws19 Gfx.Post.MotionBlur |
| wws20 Gfx.Post.DepthOfField | wws21 Gfx.Post.DepthToFuzzy | wws22 Gfx.Post.Unlock | wws23 Anim.Skinning |
| wws24 Anim.EdgeAnim | wws27 Snd.Amadeus | elf19 Snd.NextSynth | elf20 Snd.Reverb |
| elf21 Snd.MP3.Stereo | elf22 Snd.MP3.Surround | | |

Tasks: elf00 hkpIntegrate, elf01 hkpCollide, elf02 hkpCollisionQuery, elf04 KdTreeSpu, elf05 edgezlib_inflate_task, elf06 BuildShadowMapSpu
(Gfx.PB.ShadowMap), elf07 ForwardRenderingSPU (Gfx.PB.Forward), elf08 GeometryRenderingSPU (Gfx.PB.Geometry), elf09 **DeferredRenderingLightsSPU**
(Gfx.PB.Lights), elf11 DeferredRenderingSPU (Gfx.PB.DeferredSchedule), elf12 PSGKDTreeSPU, elf13 PortalZonesSPU, elf14 SPUCover,
elf15 AIThreatPredictionSpu, elf16 AITerrainReappearanceWaypointsSpu, elf17 AIObstaclesSpu, elf18 SPUAILineOfFire. elf03 and elf10 have no
registration that was found.

### What the jobs are (Killzone 3)
The SPURS instance 2010BF80 with one SPU is the sound's own: elf15, elf16, elf19, elf20 and elf21 of Killzone 3 are the synthesiser (seen running there, 28 December 2026), not the tasks of these numbers above, which are Killzone 2's.
The engine registers each job module with sub_0008A910 (image, size, name, SPU name, id); the images match these programs:

| | | | |
|---|---|---|---|
| wws00 Gfx.DecalUpdate | wws01 Gfx.DecalClipper | wws02 Anim.PBDUpdate | wws03 Gfx.CoronaUpdate |
| wws04 Gfx.Particles.VertexJob | wws05 Gfx.Particles.UpdateJob | wws06 Gfx.Particles.ManagerJob | wws07 Physics.Raycast |
| wws08 Physics.ShapeCollisionQuery | wws09 Physics.SweptShapeCollisionQuery | wws10 Physics.BroadphaseShapeCollisionQuery | wws11 Physics.RigidBodyController |
| wws12 Physics.Character | wws13 Gfx.Shadow.Spotlight | wws14 Gfx.Shadow.Infinite | wws15 Gfx.LightProbes |
| wws16 Gfx.LightProbesMerging | wws17 Gfx.PB.Forward | wws18 Gfx.PB.Geometry | wws19 Gfx.Occlusion.Rendering |
| wws20 Gfx.Occlusion.Raster | wws21 Gfx.Occlusion.Filter | wws22 Gfx.PB.Lights | wws23 Gfx.PB.DeferredSchedule |
| wws24 Gfx.Post.Zero | wws25 Gfx.Post.GrainWeight | wws26 Gfx.Post.Downsample | wws27 Gfx.Post.Upsample |
| wws28 Gfx.Post.Add | wws29 Gfx.Post.Modulate | wws30 Gfx.Post.MLAA | wws31 Gfx.Post.Transpose |
| wws32 Gfx.Post.Clamp | wws33 Gfx.Post.Blend | wws34 Gfx.Post.HBlur | wws35 Gfx.Post.VBlur |
| wws36 Gfx.Post.BloomCapture | wws37 Gfx.Post.BloomIntegrate | wws38 Gfx.Post.ILR | wws39 Gfx.Post.ILRSharp |
| wws40 Gfx.Post.Vignette | wws41 Gfx.Post.MotionBlur | wws42 Gfx.Post.DepthOfField | wws43 Gfx.Post.DepthToFuzzy |
| wws44 Gfx.Post.Unlock | wws45 Gfx.TextureStreaming | wws46 Gfx.Water | wws47 Gfx.ImageBlender |
| wws48 Gfx.Scene.KdTree | wws49 Gfx.Scene.Portals | wws50 Gfx.Occluders.Scene | wws51 Gfx.Occlusion.Scene |
| wws52 Gfx.Occlusion.Scene.KdTree | wws53 Gfx.Occlusion.Scene.Setups | wws55 Anim.Skinning | wws56 Anim.EdgeAnim |
| wws57 Snd.UpdateInstances | wws58 Game.RepresentationBlender |  |  |

Workloads: jm_hiprio 0 (wws56, wws58), jm_post 1, jm_gfx 2 (wws55 and most graphics jobs; on the task workers with 12 or more logical processors), jm_particles 3, jm_partcl_ray 4,
jm_amadeus 5, jm_physics 6, jm_raycast 7, jm_generic 8.

**Declared sizes that run past the next image** (wws01, 02, 03, 19, 20, 23): the header counts scratch memory. The size the engine transfers is smaller
(for example wws01: header 0x17980, transferred 0x4730, recompiled image 0x4780) and never reaches the next image in any of them. The recompiled images are complete.

### Geometry beside lights and shadow (27 December 2026, Killzone 3, `runtime/src/chain.cpp`)
The engine runs one chain a frame: occlusion (wws50, 19, 20, 21, 52, 53, 23) -> **wws18 Gfx.PB.Geometry**, one job of about 0.8 ms -> wws22 PB.Lights with wws48 KdTree -> wws14 Shadow.Infinite (wws13
for other shadow maps) -> the main thread goes on. wws18's end queues wws22 by a record in the view (view + 0x1A18: kind 1, the lights' schedule from wws23, what to queue). Nothing in the lights, the tree or the
shadows depends on what geometry wrote; they share only pools that all of them use with atomic commands. So the port queues the lights when geometry **starts**: with the engine's own routine (wws18 11570) and
the engine's own arguments, and marks the record (kind 2) so that geometry's end does not queue them again. The main thread waits for the same event as before, which now comes about 0.5 ms earlier.
- The lights need wws23's schedule: geometry waits up to 200 us for its flag (1.5-7 us in practice); longer, and that frame keeps the old order ("missed").
- Two pools of 256 KB blocks for commands and vertices (view + 0x1A40: 75 blocks in main memory; view + 0x1A70: 32 in video memory; one label a block, free when the GPU's label has passed it) are sized for the old
  order. While geometry runs, a late job's atomic store that would take a block is lost (as if another SPU had been faster; the program tries again) unless 3/8 of that pool stay free and the late jobs took less than
  a third of it. The job then waits up to 20 us for geometry's end or a new GPU label before it looks further: without that it went through the labels some 2,000 times a frame on the plaza, on the very lines geometry
  uses. If the pools are not found as described, the old order stays (log line). `KZ_CHAIN_STATS=1` logs how full they get: on the plaza at 340 fps 15-59 of 75 and 0-29 of 32 are free when geometry ends.
- `KZ_CHAIN=0`: the old order. `KZ_CHAIN_SWAP=n`: n flips the old order, n the new one, and so on. `KZ_CHAIN_STRESS=us`: random delays at the start, at every pool store and at the end.
  `KZ_CHAIN_CHECK=1`: the old order, and a log line for every place where a late job reads or overwrites what the geometry job of the same loop wrote (needs 1 GB more memory).
- Proof: KZ_CHAIN_CHECK in five sections: only the pools' lines, the job queue (20119380..) and the counters 014D1C00, 204CA180, 204D6180, 204E2180, 204E2200, 204EE200; no plain transfer of either sees the
  other's data. A paused scene with KZ_CHAIN_SWAP=40: byte-equal pictures in both orders (three sections, 20 of 20, but for a faint flicker of up to 9/255 in Stahl Arms that the old order has just as often).

## DeferredRenderingLightsSPU builds command buffers
elf09 is a task, not a job. It contains 23 RSX method headers as constants (begin/end, transform constants and program, shader control, blend, stencil,
colour mask, depth, texture cache invalidate, semaphore). The shadow map, forward and geometry tasks, all registered as `Gfx.PB.*`,
have practically the same set, which is a shared push buffer writer; physics, AI and post effect programs have none. Its DMA input is almost only 128-byte
records, with no transfer loop over an image. So it does not shade pixels: GRAPHICS.md section 4 is right for this program. This is a static finding; the task
has not been run. elf11 (DeferredRenderingSPU) has no RSX methods and is registered as the scheduler of these tasks.
The `Gfx.Post.*` jobs are the ones that work on pixels.

## Tasksets and tasks
`CellSpursTaskset`: six 128-bit sets, task 0 = most significant bit: 0x00 running, 0x10 ready, 0x20 pending ready (just created), 0x30 enabled, 0x40 signalled,
0x50 waiting; 0x60 u64 spurs, 0x68 u64 argument, 0x74 u32 workload; from 0x80, 0x30 bytes per task: 16 bytes argument, u64 ELF, u64 context save area with
the number of saved 2 KB blocks in the low bits, 16 bytes local store pattern. SPU programs create tasks and send signals by changing these sets
and then setting the workload's signal bit.

Local store of a task: 0x2780 the 0x30-byte description, 0x27B8 u64 taskset, 0x27C4 system call address, 0x27D4 task id, 0x2FB8 = 0x2700, 0x2FD0 exit code.
`$3` = argument, `$4` = {u64 taskset argument, u64 spurs}. System call number in `$3`: 0 exit, 1 yield, 2 wait for a signal, 3 poll (bit 0: another task of this set can run,
bit 1: another workload should run). Call 4 (workload flag) stops the program.

- Most engine tasks have no context save area, so they run to completion: they use the worker's own local store and stack.
- A task with a context save area can wait. It gets its own local store and host fiber, so switching copies nothing. **Its context save area is never written.**
- A task becomes visible as waiting only after its fiber has been left. A signal that comes earlier is kept in the signalled set.
- `cellSpursCreateTask` returns AGAIN when 128 tasks exist; the engine retries in a loop.
- Exit code containers get {code, 1}. The game imports no function that reads them, so the real layout is not known.

### Version 2 tasksets (Killzone 3: Havok)
`cellSpursCreateTaskset2` tasksets are 0x2900 bytes. Havok's SPU tasks create and join tasks themselves (elf10 creates elf11 collide tasks:
1C620 create, 1CEE0 try join), so the parts that their library reads are laid out as it expects (`T2_*` in spurs.h):
- 0x1890 u32 size (0x2900), 0x1898 and 0x189C two lv2 event flag ids, 0x18A8 u64 task name buffer (from the attribute). SPU code refuses to create
  a task (PERM) without the size and the flags. That is what hung the first level load: elf10 retried for ever, and the PPU waited for it. The flags
  are real lv2 event flags; the PPU's `cellSpursJoinTask2` here waits natively and does not use them.
- PPU joins (`cellSpursJoinTask2`, `cellSpursTryJoinTask2`) read the guest state: a number that is not in the enabled set holds no task and returns SRCH at once;
  a record whose low four bits are 2 is taken (code from +8, record cleared, number freed), otherwise the join waits (Try: BUSY), looking again every
  millisecond because SPU joins wake nobody. Havok's teardown (sub_0090C444, at the end of a level and on quitting to the menu) joins all 128 numbers,
  ignores the results and then calls `cellSpursDestroyTaskset2`; the join used to wait for numbers that held no task, which was the black screen after the
  first level (STATUS.md, 20 December 2026). SRCH is INFERRED: the game does not look at the code. `cellSpursDestroyTaskset2` shuts the workload down, waits
  until no SPU runs it, removes it and destroys the two event flags; tasks still enabled then are logged and dropped (the console's behaviour there is not known).
- 0x1980 + 16 per task: {-, u32 exit code, -, u8 PPU-only, u8 state}. State 0x11 running, 0x12 exited (0x10: its creator is done with it, which the
  creator checks: 1 or 0x12, else it stops); the SPU join takes 2, sets 4 and clears the record. Our policy writes code and 0x12 at exit, after clearing the task's sets, and only once the   creator is done (state 0x11): SPU code creates a task in steps (record with state 1, pending bit, then `| 0x10` after checking 1 or 0x12, else halt at   elf10 1CDD0), and Havok's creators sweep all 128 numbers with joins when the set is full (1A060). A task that ended inside that window was joined   by a sweep and its creator found 0 and halted (the stop after 9 minutes of play; test tasks2 reproduces it). On the console a task cannot start and   end within those few SPU instructions; here a host thread can lose its processor there (INFERRED: the console kernel's own write is not known;   0x12 is what the creator accepts). Any other state at exit stops with a message. Tasks
  created on the PPU get byte 14 = 1, which makes SPU joins return STAT, so the SPU's sweep over all 128 numbers leaves them to the PPU join.
- A task stays enabled after it exits until it is joined; then its number is free. SPU creation also counts tasks in the u16 at 0x70 and puts 4
  into the low bits of the ELF address (the policy masks them).

## Event flags and queues
Layouts are in `spurs_sync.cpp`. A waiting PPU thread is woken through an SPU port, which here counts up a native semaphore.
Event flags: Killzone 2 and elf14 set them on the SPU; Killzone 3's Bink sets one from the PPU (`cellSpursEventFlagSet`, directions PPU to SPU and any to
any, PERM otherwise) that elf00's tasks wait on. The PPU set mirrors the SPU library's (elf14 8FF0): every waiting slot (used, not yet arrived) whose
condition holds (mode 1: all of its mask, 0: any) gets its bits ORed into its received bits and the arrived mark, and its task a signal (by workload
through the instance's workload table when the flag belongs to the instance); in clear mode 0 the bits that reached a waiter are cleared. A slot that
has arrived gets nothing more until its task took the bits (elf00 12C48 clears used and arrived). A waiting PPU thread (any to any) gets its bits in the
received bits of its slot, the arrived byte, its mask cleared and an event to the flag's port. elf00's wait also refuses a mask that overlaps a waiting one
without being equal when either waits for all (AGAIN) and returns BUSY for a try that would have to wait.
The lock-free queue is implemented for the directions PPU to SPU (Killzone 2's EDGE zlib), SPU to SPU and any to any (Killzone 3's EDGE zlib, on the SPURS instance:
spurs | 1); SPU to PPU stops the program. Elements are at index modulo depth, counters run modulo twice the depth, sleeping consumers are kept in a 15-entry ring.
Any to any, read out of elf14's library (9B38 reserve a pop, 9FC8 complete it, A6B8 wake): the waiter counters of consumers are at 0x04 and of producers at 0x0C
instead of 0x30/0x50 (the SPU swaps them in while it works), producers have their own ring at 0x52, and a waiter 0xFFFF is a PPU thread that gets an event on
port byte 0x20 (consumers) or 0x21 (producers). A finished pop wakes per element one consumer (if an element is left that no woken one is coming for) and one producer
(if fewer than 16 pushes are reserved or coming). The PPU push (`push_any`) is the mirror of the SPU's pop; only the PPU pushes in Killzone 3.

## Tests
`tests/spurs/run.sh`, 7 s, 4,100 checks. The engine code linked in decides which tests can run: in this tree it is Killzone 3 1.14 (default `EBOOT`), so
`inflate`, `jobs` and `mixed`, which call Killzone 2's functions, are skipped and `inflate3`, `flag3` and `tasks2` run (929 checks).

| Test | What |
|---|---|
| rules | which stores break which reservations, A-B-A, PUTLLUC |
| atomics | 3 PPU-style and 3 SPU threads and 2 plain-store threads on one line: no update lost |
| handover | a job is never seen as done while its SPU has only just taken it |
| dma | sizes, lists, low address bits, stall, held-back commands, events |
| lockline | wake-up time and idle CPU of a thread that waits for a lost reservation |
| inflate | Python deflate data through the real EDGE PPU library, queue, event flag and elf05 tasks; 48 streams compared byte by byte; then 55,000 single elements that race with consumers going to sleep |
| jobs | 60,000 wws22 jobs on 3 job lists, built and queued by the engine's own code, run by policy0; restart and shutdown of the lists |
| mixed | 600,000 jobs and 1,440 streams compete for 3 SPUs |
| flag3 | Killzone 3's Bink flag: elf00's own wait on 4 SPU threads (the test plays the kernel's wait call) against `cellSpursEventFlagSet`; tries, any and all, bits that stay for a waiter that has not taken its bits yet, 80,000 waits racing with the sets |
| tasks2 | Havok's SPU library (elf10 1C620, 1CEE0) creates an elf11 task in a version 2 taskset whose workload never runs: number, sets, ELF flag, record, count; join of a running, an exited and a PPU-created task; a taskset without the version 2 fields is refused; a task that ends while its creator is between its pending bit and its final check, with a second creator sweeping all numbers with joins: the end waits, the sweep leaves it, the creator does not halt; PPU joins: a number without a task (SRCH at once), a running task (BUSY), an ended one (its code once), Havok's join of all 128 numbers with one task ending during it, then `cellSpursDestroyTaskset2` (workload and event flags gone) |
| inflate3 | Killzone 3: the same data through its EDGE PPU functions (A848DC queue, A84A40 task, A84660 element), an any-to-any queue and elf14 tasks; 384 streams with the producer waiting for room, then 25,000 single elements |

Measured on an i7-13700KF: wake-up after a conditional store about 30 us, after a plain store 1 ms; 0 ms CPU per second with idle workers.

Not covered: rendering, physics, animation and audio jobs with real data; tasks created by SPU code running, exiting and being joined (seen in the game only); list DMA of the post effect jobs inside a job; buffer
sharing between jobs; the printf service; shutdown while tasks are running. With `KZ_SPUS=6` only the mixed test was run.

## Open
- Does lv2 start PPU threads with VSCR[NJ] = 1 (denormals flushed in vector operations)? The executable contains no `mfvscr` or `mtvscr`, so it neither
  sets nor reveals the mode. Our vector code has to pick one; this needs a source outside the game.
- The command constant 1 in elf07, elf08 and elf09 (SPU.md) would stop the program here if it is ever issued.
