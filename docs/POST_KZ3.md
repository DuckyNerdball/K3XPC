# Killzone 3 post effects on the GPU

## MLAA

Killzone 3 (update 1.14) anti-aliases the 1280x720 frame on the SPUs before the depth of field / motion blur upsample:
wws31 `Gfx.Post.Transpose` (2 jobs), wws30 `Gfx.Post.MLAA` (5 jobs), wws31 (2 jobs), wws30 (5 jobs). This section says what
those jobs compute, measured with the recompiled jobs themselves. Status: **exact** except the console's own quirks (job band races,
0x9100's junk at line starts, the read past a line end): 0x8630 is decoded (see "0x8630"); mlaa_ref.py equals the reference with the
SPU code itself as 0x8630 on all 4 frames.

### Tools
- `tests/post_kz3/mlaa_harness.cpp` (build: `sh tests/post_kz3/build.sh`, exe in build/post_kz3): runs the recompiled jobs
  (a copy of generated/spu/wws30_*, wws31_* whose calls between functions go through a hook) outside the game on a picture file,
  with the job parameters a KZ_JOB_TRACE of the game recorded (flip 11164, level 1). Each job of a stage reads the memory as the
  stage before left it: race free (see "Races"). Switches: `MLAA_STAGES=1234`, `MLAA_LOG` (every call between the job's
  functions), `MLAA_ITEMS` (shape descriptors, blend items, single-pixel lists, with the picture line each buffer holds),
  `MLAA_SNAP=PC,N,FILE` (local store + registers before/after the Nth call of a function, the format tools/post/spusym.py reads),
  `MLAA_WATCH=LSADDR`. It needs the job images (game code, so only in build/): `python tools/post_kz3/extract_images.py` writes
  build/post_kz3/wws30.bin, wws31.bin; the exe takes `MLAA_IMAGES=dir`. This harness is the ground truth for the reference.
- `tools/post_kz3/mlaa_ref.py`: numpy/Python reference. `tools/post_kz3/check_mlaa.py [N..]`: compares it with the harness and
  with the game's own result (build/runs/k3p/dump/scene.N, mlaa.N).
- `tools/post_kz3/spuemu.py`: exact SPU interpreter for these functions (the port's float semantics, including the fused
  `recip`); `spuemu.py SNAP [PC]` checks it against an MLAA_SNAP pair (matches the harness on every call tried: 0x8630, 0x8000,
  0x8288, 0x9100). `spudis.py SNAP FROM TO`: static disassembly of a snapshot.
- `tools/post_kz3/cmp8630.py N [PASS] [--oracle] [-v]`: 0x8630's descriptors, model or the SPU code itself (`oracle8630`, run on
  line buffers built from the reference's flags), against the harness `desc` lines. `check_oracle.py`: check_mlaa with the SPU code
  as 0x8630 (`mlaa_ref.OVERRIDE8630`). `split_diff.py N [--oracle]`: per pass, where the differences start (line start, line end,
  band edge, other). `check_blend.py`: apply_z / apply_u against 0x8000 / 0x8288 on random items (all agree).
  These need the job image in build/post_kz3 (game code); snapshots base8630, z0, u0 are made there on first use.
- `tools/post_kz3/model8630.py`: fast test bench for 0x8630 models (all 0x8630 calls of the 4 frames, recorded once with the SPU code
  in build/post_kz3/oracle_rec.pkl: `model8630.py record`); `synth8630.py`: the SPU code on made-up flags (how 0x8630 was decoded).
- `runtime/src/gpu/glsl/mlaa_kz3.comp`: the GPU version, see "MLAA on the GPU". `tools/post_kz3/mlaa_kz3.comp` is the shader of 20 Dec 2026 (a thread per position,
  the scene from a buffer only), kept to compare with (`gpu_mlaa --old`).
- `tests/post_kz3/gpu_mlaa.cpp` (build: `sh tests/post_kz3/build_gpu.sh`, exe and SPIR-V in build/post_kz3): runs the shader with the
  port's dispatch sequence on a dump (optionally scaled to W x H by nearest neighbour; `--time N`: median GPU time per dispatch,
  timestamp queries; `--steps K`: only the first K dispatches). `tools/post_kz3/check_gpu.py [N..]`: GPU vs mlaa_ref, vs mlaa_ref
  with the SPU code as 0x8630 and vs the harness (references cached in build/post_kz3/ref_*.N); `check_gpu_sizes.py N W H ...`:
  GPU vs mlaa_ref on the dump scaled to other sizes.

### Memory and jobs (from the job trace)
- Frame at 0x21910400, pitch 5120, bytes A,R,G,B. User data of every job: `frame, 0x0500_00RR, flags, ids, 0x04000000`; the job
  manager's input buffer `{0x21910400, 0x22C21580 (sync line, atomics), 0x1400, 0x2006}`.
- wws31 pass 1 (flags 0x1400220x): transposes each 128x128 tile in place (tile rows 0..5: the buffer is 768 rows, rows 720..767 are
  whatever lies after the frame) and sets alpha to 0x20 everywhere. Nothing else (checked: RGB is the exact tile transpose).
- wws30 pass 1 (flags 0x1400220x): each job does 256 columns (the lines are columns, 720 long). wws31 pass 2 transposes back
  (alpha kept). wws30 pass 2 (flags 0x1400020x): each job does 144 rows (lines are rows, 1280 long), reading one row before and
  two after its band.
- The five jobs of a pass run at the same time and read their neighbours' lines at band edges: in the game, rows 143/144, 287/288,
  431/432, 575/576 and columns 255/256, 511/512, 767/768, 1023/1024 depend on timing (harness vs game: ~200 px per frame differ,
  all there). Not reproducible; the GPU version does the race-free result.

### The algorithm (one pass; pass 1 on columns, pass 2 on rows)
Edges are found once, in pass 1 (wws30 0x78a0), on the original picture, and kept in alpha:
- bits 0-3: luma `((R+G+B) * 0x555) >> 16` (0..15). For the last 4 positions of a pass 1 line (rows 716..719) the old low nibble
  stays (0x20 & 15 = 0).
- bit 4: `R+G+B` of (x,y) > that of (x,y+1); bit 5: > that of (x+1,y).
- bit 6: edge between (x,y) and (x,y+1); bit 7: edge between (x,y) and (x+1,y). An edge: some channel differs by at least
  min(alpha of the two) of the pass-1 input, i.e. the transpose's 0x20: **threshold 32 on max |dR|,|dG|,|dB|** (alpha ignored).
- Row 719 has no bit 4/6 (no neighbour below). Column 1279's neighbour is column 1 (the tiled layout: "line 1280" is the next
  row of the tile buffer); the GPU version can do this (`wrap`) or have no neighbour.
- Pass 2 uses these flags, not new edges: blended colours do not create edges. The output alpha is these flags.

Per pass, E = the edge between the two lines of a pair (pass 1: bit 7, pass 2: bit 6), C = edge along a line (bit 6 / bit 7),
P = polarity (bit 5 / bit 4). The pairs (a, a+1) are handled in order; blending changes both lines, so pair (a+1, a+2) sees line
a+1 already blended (the dependency is only within one column of the pair direction: a GPU thread per column/row can sweep).
For one pair:
1. Runs (0x9100): maximal runs of E with one P. No maximum length (a whole line).
2. Runs of length 1 (0x9930): both pixels `(self*224 + other*32) >> 8` (1/8 of the other).
3. Runs of length >= 2 (0xa060): with s = start, L = length, P0 = s-1 (0 if s = 0), P1 = P0 + L: crossings cUL = C(a,P0),
   cDL = C(b,P0), cUR = C(a,P1), cDR = C(b,P1). If there is one on both ends, a descriptor
   (sUp, eUp, sDn, eDn) = (s if cUL, P1 if cUR, s if cDL, P1 if cDR) with four end heights. A height is 0.5 (0x8000) unless the
   crossing continues into the next pair (E of line a-1 at P0 for up-left, E of b at P0 for down-left, E of a-1 at P1+1,
   E of b at P1+1), then num/den of 4-bit lumas of the corner pixels (mlaa_ref.Pass.descriptor), used if 0 <= num/den < 1,
   as 16-bit fraction (float division with a refined reciprocal, then truncation).
4. Runs longer than 2 without crossings on both ends go to 0x8630 (decoded, see "0x8630"): per line the first crossing (or
   a later strong one) starts the shape, the last crossing (keeping a strong one) ends it, heights as in 3 with lengths to the
   run's ends. Corners never reached have no offset and height 0; an end with height 0 blends only up to the middle.
5. Items (0x84c0): shapes that end before they start are dropped; per descriptor the Z shapes first (down-left to up-right, then up-left to down-right), and only without a Z the
   U shapes (both ends up / both down). Z items run first (0x8000), then U items (0x8288).
6. Blend (0x8000 Z, 0x8288 U), per pixel p of [start, last], mid = (s+e) >> 1, slope = (2 - 2h) * r(1/L) in 16.16
   (r: the code's frest+fi, which the port computes as a truncating division, see "Reciprocals"), first half k = (h + slope/2 + slope*i) >> 8 (clamped to 0xffff from the second group of
   4 on), second half k = (0xffff - slope_e * (p - mid)) >> 8; `new = (other*256 + (self - other)*(k+1)) >> 8`. Z blends line A on
   the first half and line B on the second; U blends only A. Weight towards the other line = (255 - k)/256, so 0.5 at the ends
   and 0 at the middle (classic MLAA areas, with these roundings and the halves not quite symmetric).

### Reciprocals (frest + fi)
The code takes 1/x as `fi(x, frest(x))` (0x8000, 0x8288 for 1/L; 0xa060, 0x8630 then refine it with fnms/fma for the heights).
tools/spurecomp turns that pair into `recip(x)` (runtime/include/kz/spu_ops.h): a host division, truncated because the SPU code
runs with MXCSR = truncate|FTZ|DAZ (zero/denormal x: sign | 0x7FFFFC00; |x| > 0x7E7FFFFF: 0). The harness therefore divides,
and so do mlaa_ref.f_recip and the shader's f_recip. Using the port's frest table instead (as before 20 Dec 2026) was the
largest error of the reference (e.g. L = 3, h = 0.25: slope 0x8000 instead of 0x7FFF, which flips the middle pixel of a U shape).
The console's own estimate (good to about 12 bits, table unknown) may round some slopes differently; not reproducible.

### 0x8630 (runs longer than 2 without crossings at both ends): decoded
Decoded 20 Dec 2026 by black-box experiments on the SPU code (tools/post_kz3/synth8630.py: made-up flags through cmp8630.oracle8630)
and checked with tools/post_kz3/model8630.py: mlaa_ref.Pass.descriptor8630 equals the SPU code on all 21643 descriptors of the 4
reference frames (5823 calls) and on 3029 random ones. The rule, per line (up: crossings C on line a, heights of the up corners;
down: C on line b):
- Every crossing x is a candidate **start** at x + 1 (x from s - 1 to e - 1; corner at x, length e - x) and a candidate **end** at x
  (x from s + 1 to e; length x - (s - 1)), with 0xa060's height formula (lane_height). A candidate is *strong* if its corner
  continues (E of line p for up corners, E of line b for down corners, at the corner's outer position) and the luma ratio is valid
  (0 <= num/den < 1); otherwise its height is 0.5 (no continuation, or an invalid ratio).
- Start: the first candidate; a later strong candidate replaces it while the kept one is not strong or has height 0.
- End: the last candidate, except that a strong one is only replaced by another strong one.
- A line without candidates: no offset, height 0 (0x84c0 then makes no shape with that corner; an end with height 0 blends only to
  the middle).
- Position -1 (the left neighbour of a run starting at 0) is read from position 3: the code takes x - 1 from the same quad, wrapped
  (`at8630`). So a crossing at position 3 makes a start at 0 for runs starting at 0.
- Inputs (for the record): r3-r6 line buffers p, a, b, n, r7 run list (start*4 << 16 | length-1), r8 output, r9 = 1 in pass 1,
  r10 total run length, r11 line length in bytes; it reads only alpha and 0x9100's run markers; one loop iteration per run pixel,
  the descriptor of a run is stored after each of its pixels (the last store wins). p's and n's markers do not matter.

### Constants and resolution
- Edge threshold 32 (from the alpha the transpose writes, 0x20 in the flags 0x1400220x): absolute, does not scale.
- Luma 4 bits; single-pixel weight 1/8; heights 0.5 or the luma ratio.
- **No maximum search length**: a run is as long as its edge, so nothing scales with resolution. The job bands (144 rows, 256
  columns) and the tile size (128) are the SPU's split of the work, not part of the result except the races above.
- At 2560x1440 the same rules apply per pixel. The edges are twice as long in pixels, which the algorithm handles without limits.

### Exactness (check_mlaa.py, 720p dumps 0..3)
20 Dec 2026, with the truncating reciprocal and the decoded 0x8630: RGB differs from the harness in **127 / 118 / 73 / 236 px**
(frames 0-3), exactly as with the SPU code itself as 0x8630 (check_oracle.py; mlaa_ref equals that variant: 0 px differ). With the
earlier fitted 0x8630 it was 2876 / 3353 / 2682 / 3272 px. split_diff.py puts those
remaining chains at job band edges, at line starts (runs at positions <= 3: 0x9100's junk, and chains from them up to x ~ 10),
at line ends (x >= 1271: the read past the line), plus a few not yet explained (frame 3 pass 1 column 923 rows 302-325; frame 3
pass 2 (403, 286), (500, 22-26), (500, 878)). The previous numbers, with the port's frest table for 1/x:
Alpha: exact on all four (0 px differ). RGB, pixels that differ from the harness / pixels MLAA changes: frame 0 7555 / 71369,
frame 1 8985 / 81039, frame 2 7111 / 57807, frame 3 9122 / 82201 (about 11%; without any 0x8630 model 10350, 12197, 8837, 12212).
Almost all of it is 0x8630's model (11% of its descriptors differ, and every blended line feeds the next pair). Harness vs the
game's own dump: 114-238 px per frame, all at the job band edges (races).

### MLAA on the GPU (runtime/src/gpu/glsl/mlaa_kz3.comp)
**The masks (21 Dec 2026).** Until then the run stages had a thread per position: the thread of a run's first position walked the
run one position at a time (its end, then 0x8630's search for corners), every step waiting for a read, and took the float steps of
every corner candidate. At 3840x2160 a run stage cost 0.57 ms on a sharp frame, 0.09 of it for looking at every position; long
edges set the time. Now: (1) the flags as bits, so a run's end and the next corner candidate are found a word at a time; (2) after
0x8630 has its first candidate only a strong one changes anything, and a candidate without E on the neighbouring line beside it is
weak (lane_height's `cnt`), so those are skipped in the mask (`cand_word`); (3) the two float routines have short forms on the
mantissas, `height16_short` and `slope16_short`, used for the values that occur (both arguments multiples of 256 below 2^26;
h a halfword, lengths to 16385) with the general forms behind them; (4) the apply stages read each pixel once and take the
reciprocal of a length from stage 0's table. On the same frame: flags 0.18 -> 0.20, runs 0.57 and 0.54 -> 0.17 and 0.17, apply
0.35 and 0.31 -> 0.26 and 0.23, 1.94 -> 1.04 ms together (`gpu_mlaa --time`). In the game at 2160p 1.69 -> 0.90 ms.
The same bytes as the shader before: `build/runs/mlaa4k/same.sh` (three frames of the game at 3840x2160 as the GPU drew them, and
the four scenes at eleven sizes from 97x65 to 3200x1800: 47 comparisons, `gpu_mlaa --old` runs the shader of 20 Dec, kept as
tools/post_kz3/mlaa_kz3.comp); tests/post_kz3/gpu_post on the 13 captures (every dumped window the same file as before);
and **`sh tests/post_kz3/build_arith.sh`: the short forms against the general ones for every input they are used for, on the GPU**
(height16: all 2^36 pairs of n and d below 2^18; slope16: every h and length; signs, zero and other numbers through `height16`): 0
differences; one wrong pair anywhere is found (tried at four places). The test cuts the functions out of the shader between
ARITH-BEGIN and ARITH-END.

Exact: on the GPU (RTX 3080) the shader equals mlaa_ref.py, and so the reference with the SPU code as 0x8630, on all 4 frames
(0 px RGB, 0 px alpha), and differs from the SPU harness only in its accepted quirks (127 / 118 / 73 / 236 px, see "Exactness").
Also 0 px against mlaa_ref at 2560x1440 (frame 0), 3840x2160 (frame 3), 1283x721, 1000x600, 77x45 (check_gpu_sizes.py).

How it is parallel: the only order the result depends on is along one position k of the pairs: pair (l, l+1) changes line l+1 at k,
which pair (l+1, l+2) then reads. Runs, descriptors and items depend only on the flags. So:
- stage 0 also writes the flags as bits, 32 positions a word, once along the columns (pass 1) and once along the rows (pass 2):
  E, P and C of each pass (see "The masks" below), and a table of the reciprocal's estimate for every length an item can have.
- runs stages (1, 3), a thread per pair and word of 32 positions: for each run of two or more positions that begins in its word it
  finds the run's end and its descriptor (0xa060 or the decoded 0x8630) and stores it in the run's first two entries of `runs`; its
  other positions get the run's first position. A run at position 0 also records `corner[pair]` = its end + 1 (0xa060's P1 = L there, so its items can reach one
  position past the run; at that position its op runs before or after the position's own op in the SPU's order: singles, Z, U).
- apply stages (2, 4), a thread per position and 16 pairs: each position's op (none, single 1/8, or up to two blends with their keep
  factors, computed from the descriptor as 0x8000/0x8288 do) only changes the colours of the two lines there. Line l's colour as
  pair l sees it is the original unless pair l-1 changes its second line at k, so the thread first walks back over pairs that
  do (chains of stacked edges, short), then applies the pairs in order and writes its 16 lines.
- Pass 1 works on a transposed copy (like the SPU's own transpose) so both passes read lines contiguously; pass 1's apply writes
  its result row-major through a shared-memory tile.

Bindings (storage buffers, one uint per pixel A << 24 | R << 16 | G << 8 | B unless said; sizes in bytes):
| binding | contents | size |
|---|---|---|
| 0 | scene (read only) | W*H*4 |
| 1 | stages 0-2: flags << 24 \| scene RGB transposed (x*H + y); stage 4: the result (alpha = flags) | W*H*4 |
| 2 | work: stage 0 flags << 24 \| scene RGB; stage 2 replaces RGB by pass 1's result | W*H*4 |
| 3, 4 | post_kz3.cpp's (effects picture, final): not used by this shader | - |
| 5 | runs: uvec2 per pair and position; behind them the masks | W*H*8 + 16*(W*ceil(H/32) + H*ceil(W/32)) (`kz3post::mlaa_runs_size`) |
| 6 | corner: uint per pair; behind them the reciprocals of the lengths 0..max(W, H)+1 | (2*max(W, H) + 3)*4 (`mlaa_corner_size`) |
No buffer needs clearing: every entry that is read is written first in the same frame (tested with eight kinds of garbage in all
of them, `GPU_MLAA_FILL`). Push constants unchanged: 5 uints
(W, H, stage, threshold 32, wrap 1). Needs shaderInt64.

Dispatch sequence (local size 64x1x1; a compute->compute memory barrier (shader write -> shader read|write) after each):
| stage | groups | what |
|---|---|---|
| 0 | (ceil(W/32), ceil(H/32)) | flags; work; transposed copy into binding 1 |
| 1 | (ceil(H/64), W) | pass 1 runs and descriptors |
| 2 | (ceil(H/64), ceil(W/16)) | pass 1 apply, writes work |
| 3 | (ceil(W/64), H) | pass 2 runs and descriptors |
| 4 | (ceil(W/64), ceil(H/16)) | pass 2 apply, writes the result (binding 1) |

GPU time (RTX 3080, tests/post_kz3/gpu_mlaa.cpp --time 40, median per dispatch, ms; frames 0-3, the dumps scaled by nearest
neighbour, which doubles/triples every edge's length: a fair stand-in for rendering at that size):
| size | stage 0 | 1 | 2 | 3 | 4 | total |
|---|---|---|---|---|---|---|
| 1280x720 | 0.023 | 0.065-0.175 | 0.089-0.093 | 0.065-0.102 | 0.083-0.102 | 0.35-0.48 |
| 2560x1440 | 0.081 | 0.139-0.371 | 0.136-0.150 | 0.179-0.269 | 0.135-0.144 | 0.67-1.01 |
| 3840x2160 | 0.174 | 0.231-0.564 | 0.194-0.200 | 0.276-0.414 | 0.171-0.186 | 1.05-1.54 |
(The first version, one thread per row/column sweeping the whole line, took 14-19 ms at 1280x720.) The runs stages vary most:
a run's first position does the whole run (its end, 0x8630's scans, the pointers), so long edges cost the most.

### Open points
- The port's copy of the shader (runtime/src/gpu/glsl/mlaa_kz3.comp) reads the scene from the GPU's picture when constant 0 (SCENE_IMAGE) is 1 (binding 9, a sampled picture) and
  from binding 0 otherwise, as the tests do; tools/post_kz3/mlaa_kz3.comp is the version before that (buffer only).
- Only wrap = 1 (what the port uses) is checked on the GPU; gpu_mlaa.cpp always passes it.
- The runs stages could be balanced better (a long run is one thread's serial work); not needed for the 1.5 ms target at 1440p.
- 0x9100 writes junk into the first 12 bytes of some line buffers: 0xa060/0x8630 then see wrong flags at positions 0..2 of a
  line. It is **deterministic**: 0x9100's only inputs are r3-r14 (arguments) and local store ($80-$86 are only saved to the stack),
  and spuemu reproduces it exactly. The first loop iteration stores (0x955c-0x958c, to quad 0 of the line buffers) write pipeline
  registers assembled in the prologue from loads of other quads, so the junk is pixels of other local store buffers (e.g. frame 0
  call #11: line n's quad 0 gets pixels found at 0x14d00, 0x1160c, 0x1393c: other lines of the job's ring of line buffers).
  Modelling it means modelling which line sits in which ring buffer per pair (a function of the pair index and the job band):
  possible, not done. Affects only runs starting at x (pass 2) or y (pass 1) <= 3.
- A run ending at the last pixel of a line reads one pixel past the line buffer (another buffer); the reference reads nothing.
- The port's frest table is the port's own (runtime/include/kz/spu_estimate_tables.h); the console's may round 1/L differently
  for some L, which changes some slopes by one step.


## The other effects (wws24..wws43)

Shader: `runtime/src/gpu/glsl/post_kz3_fx.comp`, one `OP` per SPU program; `steps()` in `runtime/src/gpu/post_kz3_plan.h` says which node becomes which.
Status (20 Dec 2026): **every program that occurs is bit for bit** on the 13 captures (build/runs/postcap: standing, turning, walking, firing, aiming, grenade): each
of the 57 nodes run alone on the GPU from the memory before it gives the SPUs' picture, 0 values differ. wws28 Add, wws32 Clamp and wws33 Blend do not occur and are refused.
With the whole graph in one go only the 1280x720 frame differs, by MLAA's known quirks (above).

**How the formulas were found.** `tools/post_kz3/look.py SNAP CAPTURE NODE ROW,BYTE` runs a job from a snapshot of its local store (build/runs/postsnap) and prints the
formula behind output bytes: a fused step shows as `(a * b + c)` in one bracket, a product and a sum as `((a * b) + c)`; `rcp_est` is the pair frest + fi, which the port
computes as a truncating division, `rsqrt_est` the pair frsqest + fi = 1 / sqrt, two truncated steps. What depends on the pixel's position shows as a constant there,
so those parts were read in the disassembly (`tools/post_kz3/spudis.py`): the job's main function calls a kernel once per tile or per row.

**Floats.** The SPUs (as the port recompiles them) cut every float step off towards zero, fused steps once. The shader does these steps in integer arithmetic on the
bits of the numbers (`xmul`, `xadd`, `xfma`, `xfms`, `xfnms`, `xrecip`, `xrsqrt`, `xtou`, `xtoi`), so no driver's rounding, contraction or fma matters. 32-bit integers
only (`umulExtended` for the products).

**Coordinates that are walked.** Vignette, ILR and ILRSharp do not work a pixel's coordinate out from its position. They add a step per group of 4 pixels and per row,
every sum cut off, and ILR and ILRSharp do not start a row afresh: they take the row's length off where the row before ended, so a coordinate depends on all rows above
it in the tile (it drifts by 3 to 13 units in the last place per row). `xwalk` repeats that with whole numbers; it walks one row and then steps over all following
rows that only move beside it (same powers of two for every sum), so a pixel costs two rows at most here, not up to 89. Vignette and ILRSharp count from their tile's corner: the tile
size is in the push constants (`tw`, `th`, appended to `Push`: 72 bytes now).

Per program (values compared over the 13 captures; all 0 different):

- **wws24 Zero**: clears the picture. 11980800 values.
- **wws25 GrainWeight**: alpha = min(2 * curve(l), 255) with l = r * 0.3 / 255 + g * 0.59 / 255 + b * 0.11 / 255 of the first input, the curve 128 bytes (low byte of the parameter
  words) read at l * 127 - 0.5 between the two nearest; colour from the second input. Was exact already (float helpers that cut off). 748800 values.
- **wws26 Downsample**: half the size, the two rows averaged first, then the two columns. 32-bit pixels round up each time ((a + b + 1) >> 1), 64-bit pixels (4 x 16 bits)
  cut off ((a + b) >> 1): that was the fault, Killzone 2's program took four pixels of one row. An odd row at the bottom is left out (45 rows become 22). From look.py on the
  8-byte snapshots. 4492800 and 993200 values.
- **wws27 Upsample**: twice the size, 9, 3, 3, 1 sixteenths of the nearest four, summed and divided once; variant 0x10 adds it to the output, 0x8 lays it over by its
  alpha ((was * (256 - a) >> 8) + new), both limited to 255 or 65535. Was exact already. 90837760 values in four variants.
- **wws29 Modulate**: each channel times trunc(parameter * 256), >> 8. Was exact already. 6983600 values.
- **wws34 HBlur, wws35 VBlur**: 1 6 15 20 15 6 1 across or down, / 64, the picture's edge pixel repeated; variant 0x40 divides by 32, variant 0x20 counts the outer four of
  alpha twice. Was exact already. 22460400 values in four variants each.
- **wws36 BloomCapture** (320x180, 64-bit out): c' = byte * (1 / 255, as 0x3B808080) per channel; l = clamp(fma(0 * a' + 0.3 r' + 0.59 g' + 0.11 b', p132, p133), 0, 1);
  k = clamp(fma(a', 4, l), 0, 1) * curve(depth); out = touint(c' * k * 255 * 8) for red, green, blue and touint(k * 255 * 8) for alpha. The curve: d = clamp(fma(depth, 127, -0.5), 0, 127),
  the two nearest of 128 entries t(i) = fma(b - (b / 255) * 255, 1 / 255, b / 255) of the parameters' top bytes, mixed as fma(t0, 1 - e, t1 * e). Against Killzone 2's: eighths, not
  sixteenths, and every step in the console's order. From look.py on the inner tile. 2995200 values (before: 0.2 % off by one, 239081 further off).
  It also **measures the brightness**, beside its picture: b + 8 * max(b - 0.75, 0) + 4 * k of every pixel is summed per tile, times 255 cut to a whole number, and added atomically (code 0x6FC0) to the word
  in main memory at parameter 134 (the engine's world + 2D18). PPU 20C010 takes the sum (+2D20, number of pixels +2D1C), 20BE58 makes the mean of it, and that sets the exposure. See "The exposure meter".
- **wws37 BloomIntegrate** (64-bit in, bytes out): i = min(value >> 3, 255); c = clamp(i * g, 0, 1) with g = fma(p0 - (p0 / 255) * 255, 1 / 255, p0 / 255); red, green, blue = touint(c * 255),
  alpha = touint((0 * a + 0.3 r + 0.59 g + 0.11 b) * 255). From look.py. 2995200 values (before: 6.3 % off by one, 343772 further off).
- **wws38 ILR** (lens reflections, 160x90, one job, no parameters): eight copies of the picture, scaled about its middle by Killzone 2's eight factors (2 x -0.238, -0.278, -0.385, -0.556,
  -0.714, -0.769, 2.5, 1.25, as floats in the program) and tinted with Killzone 2's eight weights, are summed per channel, limited to 65535 and divided by 256; alpha 0. The sample of
  copy k is column clamp(int(x * (w * scale)), -w / 2, w / 2 - 1) + w / 2, the row likewise with y and h. x starts at -1 (the four pixels of a group at -1, d - 1, 2d - 1, 3d - 1, d the
  refined 2 / w), grows by 4d per group, and at a row's end 2 is taken off; y grows by the refined 2 / h per row. Found by running the job symbolically for every pixel (the eight source
  positions and weights) and by the loop's set-up and end in the disassembly (kernel 0x5610, body 0x5A60..0x7118, row end 0x7128). 748800 values (before: 1.5 % off by one, 9813 further off).
- **wws39 ILRSharp** (320x180 in place; new in Killzone 3): adds the small picture of the reflections (160x90, handed over as further parameter blocks; parameters 4..7 its part x0, y0, x1, y1,
  parameter 0 its row length) to the output: each pixel takes one pixel of it, turned about the middle and 0.7 times as large (index = int(coordinate * size * -1.42857134), clamped),
  times 50, 20, 10 / 256 for red, green, blue, added with a limit of 255. The coordinate runs from -1 to 1 over the picture and is walked through each 160x60 tile as said above.
  A pixel reads only itself of the output, so it works in place. From look.py (address and factors) and the disassembly of 0x4BD0..0x52DC. 2995200 values; the captures only show the
  mapping where the small picture is bright, so `tools/post_kz3/check_sharp.py` runs the shader on a made-up picture whose pixels name their place: all 57600 pixels take the pixel
  the formula says, and the SPU job itself (all 6 tile snapshots, run symbolically) took the same.
- **wws40 Vignette** (640x360 in 4x6 tiles, and 160x90): t = clamp(d * r - r * p0, 0, 1) with r = 1 / (p1 - p0) and d the distance from the middle (1 / (1 / sqrt(X * X + Y * Y)), X and Y from -1 to 1);
  k = t * t * (byte 15 / 256 * 1.00392163); out = touint((c' * (1 - k) + colour * k) * 0.99609375 * 256) with c' = byte / 256 * 1.00392163, the colour from parameter bytes 14, 13, 12 and 1
  for alpha. X: per tile from 2 * x0 - 1 in steps of ((2 * x1 - 1) - (2 * x0 - 1)) / (tile width / 4), the four pixels of a group at -1, -0.75, -0.5, -0.25 steps, one step added per group;
  Y: y0 plus (y1 - y0) / tile height per row, then 2 * y - 1; x0 = tile / tiles with the refined reciprocal. From look.py and the disassembly of 0x4B88 and 0x5280. 12729600 values
  (Killzone 2's 1 - r^8 was another effect).
- **wws41 MotionBlur**: 12 samples along the velocity (red and green of the second input minus 128), 6 each way, at (d * s) >> 16 pixels for s = 280, 840, 1400, 1960, 2520, 3020 (backwards
  (-d * s) >> 16), clamped to the picture. A sample counts 1 + alpha / 16, the outermost of each direction half. The console sums floats, but no sum needs more than 21 bits, so the
  shader sums whole numbers; then out = touint(sum / weight * (velocity's alpha / 256) * 256), all four channels. From look.py and the disassembly of 0x4B88, 0x51F0, 0x5460; the largest
  step (6 pixels) and the corners were checked with a symbolic run. 11980800 values (before: 27.5 % off by one, 121073 further off).
- **wws42 DepthOfField**: a pixel whose fuzziness fz (alpha of the second input) is 0 stays. Otherwise the pixel and 36 around it in a disc of radius 3, at (offset * 512 * fz) >> 16 pixels,
  clamped to the picture, are summed one after the other in the order of the job's table (`DOF_TAP`). A sample is ((v / 256) * 1.00392163) * ((its fz / 256) * 1.00392163) with v = c + (a * c >> 4),
  255 in place of c for the weight. out = min(touint(sum / weight * min(fz' * 16, 1) * 0.99609375 * 256), 255), laid over what was there by its alpha. No snapshot had blur, so the order of the
  sum came from a snapshot with the fuzzy input patched. 11980800 values (before: 0.04 % off by one). The captures' largest fz is 48 (one pixel of reach); fz = 255 at the corners was checked symbolically.
- **wws43 DepthToFuzzy**: alpha = touint(clamp(p0 * depth + p1, 0, 1) * (p2 * 255 / 256) * 256). Was exact already. 2995200 values.

**Test.** `sh tests/post_kz3/build_post.sh && ./build/post_kz3/gpu_post.exe build/post_kz3/post_fx.spv build/post_kz3/mlaa_kz3.spv build/runs/postcap/*.bin` from the port folder. One
line per program and variant: values, how many differ, GPU time of one such node alone (`--time N`: the quickest of N + 1 runs; an idle GPU clocks down, so times jump by 3x between runs).
`-n NODE` lists the first differences, `-x X Y` the inputs around a pixel, `-v` also where the whole graph's memory differs and which node wrote there last.

**Cost** (RTX 3080, quickest of 31, a clocked-down GPU): MLAA 1.6 ms; depth of field 0.18 (about 1.3 if the whole picture is out of focus), ILRSharp 0.15, vignette 0.15 for both nodes,
motion blur 0.08, ILR 0.08, the rest 0.02 to 0.06 each; the whole graph (57 nodes, 54 steps) about 3 ms, 0.5 ms more than with Killzone 2's inexact formulas.

**Not covered by the captures**: other picture or tile sizes (steps() refuses what the formulas assume away: ILR needs one tile, a width in blocks of 20 and no parameters; ILRSharp tiles
in blocks of 20 and a part inside its picture); ILR's flag 0x2000 (another code path, refused); odd heights in ILR and ILRSharp.

## In the port (21 Dec 2026): the whole graph on the GPU
Code: `runtime/src/post.cpp` (Killzone 3 section: takes the engine's graph), `runtime/src/gpu/post_kz3_plan.h` (reads a node back into one operation over a picture, makes the
steps, records the commands; the offline test uses the same code), `runtime/src/gpu/post_kz3.cpp` (runs it), `glsl/post_kz3_fx.comp`, `glsl/mlaa_kz3.comp`, `glsl/post_kz3.comp`.

**The engine's side.** PPU 20C010 (graph) runs once a frame, after the RSX has drawn the scene and its copies: it waits for a free frame in jm_post's queue (8B64C), swaps the
buffers of two effects (world + 2D10 ff.), queues every enabled node (20BED4), then the job that unlocks the command queue (graph + 248, wws44). World: `*(13BE454)`; nodes:
world + 18D4 count, + 18D8 pointers. Node: +0 u16 jobs left, +4 number of jobs, +8 the jobs (u64 each), +C on with / +10 off with these effects, +14 which word of the
graph's masks (graph + 258 + 4 n). Seen in play: 57 nodes, masks 19F / 1019F, three graph objects in turn. Job lists and user data: the head of post_kz3_plan.h.
Both functions are hooked (hooks.txt). 20C010 reads the enabled nodes into a plan; if every node is understood (`parse`, `steps`) and the scene of this frame is on the GPU,
the plan goes to the queue thread and the original runs with 20BED4 doing nothing: the wait, the swap and the Unlock job stay the engine's. Otherwise the original runs as it
is and the log says why, once per reason: "post effects: left to the SPUs, ..." (KZ_POST_REFUSE=N leaves every Nth frame to them, for tests).

**The frame.** The RSX copies the finished scene (C1300000) to main memory 0x21910400 as one line of 3686400 bytes (NV0039, transfer.cpp). There `kz3_scene_copy` runs MLAA's
first stage on the scene's own picture, at the internal resolution (the shader reads the picture; there is no copy of the scene), and the copy to memory is left out while the
last frame's effects ran on the GPU. Nothing else reads the frame (BloomCapture measures its 320x180 copy): in a job trace of two flips only wws30/31 and the last Upsample (wws27) transfer it. When a frame is left to
the SPUs after its copy was left out, `kz3_post_forget` copies the scene to memory then (reading it on the PPU thread brings it back), so the SPUs get what they would have had.
When the engine's last 3D draw takes the frame as a texture (M1310400, 1280x720 A8R8G8B8), `kz3_post_texture` runs the graph: the mirror's steps, MLAA's other four stages, and
the Upsample that lays the picture of the effects (640x360, taken from the mirror) over the frame, written straight into the picture that is shown (R8G8B8A8, a storage image).
At 1280x720 this is the SPUs' result bit for bit except MLAA's quirks (above); at a higher resolution the same filters reach the new pixels.

**Everything else** runs at the console's sizes (with ORIGINAL; see POST PROCESS RESOLUTION) in the mirror: a buffer of words that stands for guest memory 21CD0400 to 2207E700 (4 MB), the parameters behind it. 53 nodes
become 50 dispatches; a barrier stands only before a step that touches what an earlier one of its group wrote. The pictures the RSX drew for the effects (21CD0400 640x360
colour, 2201C000 320x180 depth, 21FAB800 320x180 velocity; 21E92400 when the engine does not clear it) are copied in on the GPU (`surface_to_buffer`, at the console's size
whatever the internal resolution: what the SPUs would have read), or from memory when they are not surfaces (logged). They are no longer copied to memory: K2XPC's rule for
such pictures (`for_post` in surface.cpp) applies. The small picture the last draws use (22062500, 160x90: grain weight and reflections) is handed out as a texture from the mirror.

**Switches.** KZ_POST_GPU=0: the SPUs do everything, as before (the picture is then their 1280x720 at every resolution). KZ_POST_CHECK=1: the SPUs compute every frame too and
the frame (at 1280x720) and the small picture are compared each frame (log "post check"); KZ_POST_CHECK_DUMP=DIR writes frame 60 of both. KZ_POST_CAPTURE=DIR[,LO,HI]: whenever
DIR/go appears ("COUNT STEP"), frames are written with the memory before the graph and what each node changed, nodes run one at a time on the SPUs (tests/post_kz3/gpu_post).
KZ_POST_SNAP=DIR: local store of post jobs as they start (tools/post_kz3/look.py). While an RSX capture is written (F9) the SPUs do the frame.

**Measured** (RTX 3080, i7-13700KF, the checkpoint in Evacuation Orders, uncapped; the scene there varies from run to run, so the frame rates are indicative):
| 1280x720, uncapped | post effects on the SPUs (KZ_POST_GPU=0) | on the GPU |
|---|---|---|
| frame rate at the checkpoint | 101-102 fps | 148-166 fps |
| SPU time of the post jobs (KZ_JOBSTATS, wws24..wws43) | 22.0 ms a frame (wws30 4.6, wws27 3.9, wws42 3.6, wws41 3.2, wws31 2.0, wws35 1.1, wws40 0.9, the rest 2.7) | 0 (only wws44 Unlock, 2 us) |
| reading the graph on the PPU thread | - | 83-106 us a frame (57 nodes, about 700 job lists) |
| pictures copied to guest memory | the scene (3.7 MB) and the effects' inputs each frame | none (4 copies in a whole run) |

KZ_POST_CHECK=1 at 1280x720 in the running game (standing, enemies firing): over 9600 frames the small picture (22062500, 160x90) had **0 values different in every frame**; the
frame differed in 0.031 % of its pixels (100 to 450 a frame, at most 1855 in one), which is MLAA's quirks (the console's races between its jobs at band edges, see "Exactness":
the same number as when only MLAA and the Upsample ran here). One frame in 9600 had 318 pixels off by one and none further: a parameter the engine changed while the SPUs were
working (the GPU takes the values of the moment the graph is submitted), as in Killzone 2. With the scene read from its picture and the result written into the shown picture
(the check then reads that picture back): 1800 frames, 0.040 % of the pixels (at most 2192 in a frame), the small picture again 0 in every frame.
GPU time (KZ_GPU_PASSES): at 3840x2160 (145 fps while measured, 5.50 ms of GPU time a frame in all) the post effects take
2.01 ms: MLAA's four later stages and the Upsample 1.53, the graph's 50 dispatches 0.28, MLAA's first stage on the scene 0.15, the three input pictures 0.04. Before
(MLAA and the Upsample on the GPU, the rest on the SPUs): 2.42 for MLAA and the Upsample plus 0.72 for a copy of the scene into a buffer, which is gone, as is the copy of the
result into the shown picture. Frame rate at 2160p: 71-75 fps before, 142-149 now (the frame no longer waits for the SPUs). At 1280x720 a measurement fell into a stretch where
the game ran at 27 fps for other reasons (GPU clocked down): MLAA and Upsample 1.17, graph 0.64, scene 0.22 of 8.27 ms in all, so about a quarter of the GPU's time there;
the whole frame took 2.5 ms of GPU time at 150 fps.

**What is left to the SPUs and when.** A frame is left to them, whole, when a node is not understood (wws28 Add, wws32 Clamp, wws33 Blend have not been seen; a shape or flag
that `steps` does not know), when MLAA comes without the Upsample over the frame or a node other than those touches the frame, when the scene's copy was not seen for this
frame, on a card without 64-bit integers in shaders, and while a capture is written. Not seen in play so far (the checkpoint in Evacuation Orders, standing, turning, walking,
firing, aiming, a grenade); cut scenes, the death camera and other levels have not been run with the check.

## The exposure meter (27 December 2026)
From 21 to 27 December the port left BloomCapture's sum out, so the engine read 0, took every scene for pitch dark and went to its highest exposure: dark scenes were more than twice as bright as on the PS3 (the user saw it in the film
at the start of Six Months On, section 2). KZ_POST_CHECK had not shown it, because there the SPUs run too and wrote the sum. Now the shader adds it up (`m[pic + tile]`), the sums come back with the frame's fence, and `kz3_post_meter()`
gives the newest to the engine before it walks the next graph (a frame or two later than on the console, which the engine's slow adaptation hides); without a result of the last 8 graphs it says "no pixels", and the engine uses its default.
- KZ_POST_CHECK=1 compares it too (log "post check: exposure meter"): over 300 graphs 0.02 % too high on average, 0.024 % at most.
- KZ_POST_GPU=0 against the GPU, two games side by side: the same course of the meter in Six Months On 2 (its film) and Icy Incursion 2 (mean 212 and 216, 0.984 correlated with the clocks lined up by hand); the same mean colours in Six Months On 3.
- BLOOM off keeps the exposure: the node still runs, only its picture is left out.

## POST PROCESS RESOLUTION (27 December 2026)
GRAPHICS; `post_process_resolution` 0 (ORIGINAL, the default), 720, 1080, 1440, 2160, never above the picture's height. The older setting `post_resolution` only made the RSX's two input pictures larger, which were then read at
640x360 again: it had no effect, its row was not in Killzone 3's menu, and the old line in the file is ignored.
- `lift()` in `post_kz3_plan.h` exchanges the steps that make 640x360 pictures of the overlay (how far out of focus, motion blur, depth of field, bloom laid over, vignette) for those of `glsl/post_kz3_hi.comp`, S = 2, 3, 4 or 6 times as large, at the same
  places in the graph. Bloom, reflections, grain and the exposure meter stay as they are. A graph it does not know, or a frame whose input pictures are not there at that size (the first after a change), is made at the console's size, with a log line.
- Distances grow with S and get more samples, so an effect keeps its size on the screen. Discs of more than 2 (S = 6: 3) pixels between two points come from a picture that much smaller, as in K2XPC. The velocity stays 320x180 (the console's), read between its pixels.
- ORIGINAL runs the code from before, bit for bit; KZ_POST_CHECK=1 always uses it. Memory: 10, 29, 52, 105 MB. Tests: KZ_POST_HEIGHT, live row `gfx/15/STEPS`.
- Checked: 16:9 and 21:9, each effect off, standing still with the setting going back and forth (mean brightness 45, 45, 44, 45), a circling camera (even blur, no bands).
- **Cost** (RTX 3080, 4K). At the checkpoint: ORIGINAL 205.7 fps (4.24 ms of GPU time a frame), 720 203.3 (4.30), 1080 190.9 (4.60), 1440 179.5 (4.95), 2160 150.0 (6.03); the build before 203.9 (4.28). In the film with strong depth of field
  (Six Months On 2) the graph takes 0.55 ms with ORIGINAL, 0.83 with 1080, 2.28 with 2160; the whole frame 5.8, 6.0, 8.4 ms.

### Faster at the higher resolutions (27 December 2026, later)
- **One pass:** motion blur, depth of field, overlay and vignette of a pixel are done one after the other in one thread (`FUSED`, `fuse()` in post_kz3_plan.h), each rounded as before; when the effects are as large as the picture it is also laid over the
  frame there (`FUSED_FRAME`) and written into the picture that is shown. **From the pictures themselves** (`DIRECT`): no copies of colour and depth into buffers first. `KZ_POST_HI=old`: as it was; `check`: both ways each frame and compared
  (`checkapart`: without the last step, then equal to the bit; with it up to 1 of 255 differs, one rounding less).
- **MLAA (`SPARSE`):** only what edges touch is read and written: stage 0 writes the masks, the runs and the chains of runs that share pixels are listed and get a thread each by indirect dispatch, in place. No transposed copy. The list tried on
  21 December covered only the run stages and gained nothing; the gain is in the apply stages. Tests: `build/runs/mlaa4k/same.sh`, `KZ_MLAA_DUMP=DIR` (then `gpu_mlaa old.spv n.in OUT W H --old` **writes** OUT: compare it with n.out).
- 4K with 4K effects: 5.96 -> 3.78 ms of GPU time a frame, everything together.

## Switches (22 Dec 2026)
`kz3post::switch_off(plan, off)` (gpu/post_kz3_plan.h) changes the graph before the steps are made; bits in gpu/post.h. Nothing off: the graph is not touched.
- motion blur: its node writes zeros. Depth of field: its node is left out. Lens reflections: their additions to the bloom are left out. Bloom: the composite is left out, or, with reflections on, they take its place. Vignette: the node in
  place on the frame is left out. Anti-aliasing: MLAA's four stages are skipped, and what reads its result reads the frame (`UPSAMPLE_PLAIN`).
- Film grain: the program runs with 128 zero weights, as the game itself does in a level without grain (4-2). The log names the weights ("the scene's grain"): 8-2 has the most (72), 3-2 51, 6-2 25.
- Colour grading is no SPU effect: the fragment program that ends in the curve and colour tables (71ACAA10CB438FEF in every level seen) gets a copy without these reads (`fprog_ungraded`, gpu/pipeline.cpp).
- Tests: `KZ_FX_OFF=bits` for a run, `KZ_FX_LIVE=file` while it runs, `build/fxset.sh NAME` (a picture per effect), `build/multi.sh "3 2" "8 2" ..` (several sections at once).

## Other shapes (ASPECT RATIO, 26 December 2026)
The effects keep the console's numbers of pixels (640x360 and smaller), so with another shape a pixel there is wider or higher, and glows would be stretched (twice as wide at 32:9). `SHAPE` (constant_id 1 in `post_kz3_fx.comp`): the blurs and the disc of
depth of field reach over fewer pixels in that direction, as in K2XPC; what the velocity's blur gains (78 / 64) is held. At 16:9 nothing of it is compiled: KZ_POST_CHECK still finds 0 values off in the small picture. MLAA and the last Upsample
work at the real size. Film grain is as wide as the picture (its texture is stretched with it), as is the vignette.

## With the card's own arithmetic (30 December 2026, Steam Deck)

The programs are checked bit by bit against the SPUs because `post_kz3_fx.comp` makes every sum and product of the console by hand, on integers: an SPU cuts off towards zero in every step, a graphics card rounds to the
nearest. That costs ten to twenty instructions for one. A Vulkan driver can be asked to cut off as well (VK_KHR_shader_float_controls: RoundingModeRTZ and DenormFlushToZero for 32 bits), and then the card's own
multiply, add and fma ARE the SPU's. The same source is compiled a second time with `-DNATIVE` (`make.cmake`, `post_kz3_fx_native_comp`):

- `xmul`, `xadd`, `xfma` .. are one instruction. `xrecip` and `xsqrt` start from the card's estimate and walk to the largest number that is not too large, by the sign of what fma leaves over.
- Vignette, ILR and ILRSharp step through a tile with sums that are cut off, so a pixel's place depends on all steps before it; the shader walked there anew for every pixel (up to 180 steps, 1.5 ms a frame on the Deck for the two
  vignettes alone). The places never change: `tables()` in `post_kz3_plan.h` makes them once on the processor (0.7 to 6 KB each) and they lie behind the parameters.

Used for MOTION, DOF, CAPTURE, INTEGRATE, VIGNETTE, ILR and ILRSHARP, and only with Mesa's driver for AMD (`vk.cuts`), because only there every result was compared. `KZ_POST_NATIVE=0` switches it off. The integer form is the same SPIR-V, byte for
byte, as before, and is what Windows runs. If a graph has tiles that `tables()` does not know, that frame is made with the integer form.

Test: `NATIVE=1 gpu_post fx_native.spv mlaa_kz3.spv CAPTURE..` (it also builds for Linux). Every program: 0 values differ from the console; the whole window is the same byte for byte as with the integer form. On the Deck at 1000 MHz, milliseconds:

| | integers | card's own |
|---|---|---|
| Vignette (a node) | 0.70 | 0.05 |
| ILRSharp | 0.49 | 0.03 |
| ILR | 0.17 | 0.02 |
| Depth of field | 0.20 | 0.07 |
| BloomCapture | 0.15 | 0.02 |
| Motion blur | 0.31 | 0.21 |
| The whole graph | 5.13 | 2.84 |

MLAA was tried as well: 1.52 -> 1.48 ms, not worth a second form. It waits for memory, not for arithmetic.
