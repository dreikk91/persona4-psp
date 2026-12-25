# Guarded geometry in battle: offline analysis (b536, encounter 512)

Why the Shadow Yosuke battle (encounter 512, stage `F222_001.P01`) runs at 10-13 FPS on the PSP, and how much each way
of batching the stage's geometry could recover **without adding a triangle**. reVC-psp's approach is described in
[revc_reference.md](revc_reference.md).

## What the PSP showed (b535-b536, profiler off, hitch log off)

| Arm | Frame | CPU |
|---|---|---|
| battle 512, as is | 75-83 ms | 75-83 ms, GE wait 0.05 ms |
| `p4_guard_clip 0` (test only: big triangles then drop or break) | 33.7 ms | 33 ms |

The GE is idle; the frame is the CPU. `world direct body us: not kept none` ~9.1 s per 256 frames, i.e. **~35.6 ms a
frame** in RenderWare's body for atomics whose static list is not kept (`why 3` = SL_WHY_GUARD: the cut depends on
the view, and the battle camera always moves). Per geometry (b536 `world direct top`, per call):

| Geometry (F222_001) | Calls a frame | us a call | ms a frame |
|---|---|---|---|
| 1152 v, 2 meshes (576 tris, `parts_02`) | 6 | 2275 | 13.6 |
| 18 v | 21 | 318 | 6.7 |
| 132 v | 8 | 393 | 3.1 |
| 352 v, 2 meshes | 4 | 715 | 2.9 |
| 6 v | 13 | 214 | 2.8 |
| 83 v | 4 | 374 | 1.5 |
| 27 v / 21 v | 5 / 5 | 256 / 250 | 1.3 / 1.2 |

A 6-vertex, 4-triangle atomic costs 214 us a call: most of the cost is the body's fixed work, not cutting. Roughly
`~220 us + ~1.8 us a vertex` a guarded call.

## Recording and tool

- `p4_camlog N` (b536, [camlog.h](../port/camlog.h)): N frames of the drawing camera (view-projection as
  guard_matrix, near plane) and every static atomic seen (static pack key, model matrix, sphere) into
  `ms0:/PSP/GAME/P4/camlog.bin`, written on the disk thread. Recorded on the PSP: battle 512 from its start, 1800
  drawn frames, 1024 atomic rows (an atomic shown with a new matrix is a new row; the cap was reached).
- [tools/guard_offline.py](../tools/guard_offline.py): matches the atomics to the ISO's geometry by key (21 of 21),
  replays the camera with port/clip.h's test (w >= near, |x|, |y| <= 8 w; visible |x|, |y| <= w), every 4th frame.

## Result (per analysed frame, 450 frames)

Schemes: **A** current runs of 8 consecutive triangles (`p4_guard_chunk`), RenderWare body each frame; **B** reVC
8x8 cells over the geometry's two widest axes, body each frame; **C** prepared packets in the original order, runs of
N triangles, no body; **D** prepared packets from B's cells cut into runs of at most N, no body.

| | A | B | C (N 64) | C (N 16) | C (N 8) | D (N 64) | D (N 8) |
|---|---|---|---|---|---|---|---|
| guarded atomics (RenderWare body in A/B) | 68.9 | 68.9 | 0 | 0 | 0 | 0 | 0 |
| groups drawn whole | 326 | 591 | 55 | 163 | 326 | 591 | 745 |
| groups tested | 72 | 29 | 35 | 59 | 72 | 29 | 41 |
| triangles tested one by one | 575 | 414 | 1790 | 930 | 575 | 414 | 312 |
| triangles cut | 6.3 | 6.3 | 6.3 | 6.3 | 6.3 | 6.3 | 6.3 |

(68.9 guarded atomics a frame offline; the PSP counted ~80 bodies a frame, 20,366 per 256.)

- **Cutting is not the cost**: about 6 triangles a frame actually cross the band and need cutting.
- **Goal 1, fewer triangles tested (grid)**: 575 -> 414 (-28 %) at the same group size class; D with runs of 8:
  312. At ~1-2 us a tested triangle this is ~0.3-0.5 ms a frame.
- **Goal 2, no RenderWare body for guarded atomics**: ~69-80 calls a frame of ~220 us fixed work plus ~1.8 us a
  vertex, the ~35 ms measured. Prepared packets (C/D) replace it with a sphere test, a box test per group and the
  tested triangles: estimated **~3-6 ms**, i.e. most of the ~35 ms.
- C needs small runs to match A: with 64-triangle runs (the current `--world` packets) it tests 3x the triangles
  of A; with 8 it equals A. The grid only pays inside packets (D), and its gain is small next to goal 2.

## Order

B and D change the triangle order inside 22 of the 26 meshes. Every 3D draw here blends and alpha-tests, so a
regrouped mesh can look different where its own triangles overlap. C keeps the order exactly. Plan: build C first
(order-safe), and use D only for meshes whose order cannot matter (to be decided from the texture's alpha: no texel
between the alpha-test reference and 255).

## Plan (no tessellation)

1. Guarded world packets for battle stages: the v3 local entry format (flat, 5650, s8/s16), plus per-run boxes
   in the original order (C, runs of 8-16), drawn from prepared commands; per frame only the sphere and box tests
   and the tested runs' triangles. Measure on the PSP against 75-83 ms.
2. Then D for meshes whose order is safe.
3. Splitting edges (reVC's budgeted retry) only if 1-2 leave cut-heavy groups; today only ~6 triangles a frame cut.

## b538: prepared world packets for encounter 512 (PSP results)

Built: P4ST_WORLD v3 ([static_pack.h](../port/static_pack.h), [static_world.h](../port/static_world.h),
`tools/psp_static_pack.py --world-path F222_001 --run N`): the b534 vertex layout (u16 UV, 5650 colour or 4444 for
translucent prelight, s8 normal, s16 position, no index buffer), each mesh's triangles in their own order cut into runs
of N, the runs back to back. Per frame: the whole-model box first (inside: the mesh lists as one recorded CALL, b531);
otherwise every run's box: inside runs go out as merged PRIM ranges (one VTYPE/BASE/VADDR a range), runs outside are
skipped, crossing runs are cut on the CPU in place (order kept). [world_direct.h](../port/world_direct.h) keeps such an
atomic as `WD_PACK` and calls the packet with its matrix every frame (a moving piece only changes its matrix), without
RenderWare's body; `p4_world_pack 0` sends it through the body again (A/B). Only `F222_001.P01` (24 world entries,
121 KB) is in world form in these test packs; the default pack is unchanged.

PSP, b538, encounter 512 from field 9 4, the Teddie dialogue with its camera (steady windows, profiler and hitch log
off; each pack: windows with `p4_world_pack` 1, 0, 1):

| Pack | Frame (ms) | WD_PACK off (body) | Runs a frame | Merged ranges | CPU-cut runs | Triangles through the clipper | Pack groups | Arena used | Heap free |
|---|---|---|---|---|---|---|---|---|---|
| reference (F222 local entries) | 73.2 | - | - | - | - | - | 1010 KB | 5037 KB | 3.23 MB |
| world, runs of 8 | **48.6** | 50.5 | 593 | 65 | 77 | 177 | 1102 KB | 4977 KB | 3.29 MB |
| world, runs of 16 | 53.8 | 55.9 | 303 | 42 | 66 | 223 | 1099 KB | 5285 KB | 2.98 MB |
| world, runs of 32 | 59.8 | 62.0 | 161 | 34 | 48 | 284 | 1098 KB | 5296 KB | 2.97 MB |

- Runs of 8: **73.2 -> 48.6 ms (-24.6 ms, 13.7 -> 20.6 FPS)**, no triangle added.
- Most of it comes from the packets themselves: through the body (`p4_world_pack 0`) they still save 22.7 ms; skipping
  the body adds ~2 ms. The body's "not kept" time fell from ~37 ms to ~4.4 ms a frame (the rest: atomics outside F222).
- Smaller runs win: the crossing runs' triangles go through the float clipper; fewer triangles there beat fewer PRIMs.
- Memory: +90 KB of pack groups, the static lists for F222 no longer recorded (arena -60 KB with runs of 8); heap
  free about the same.
- Pictures: screenshots of the dialogue with runs of 32 look right (no cracks or holes seen); the GE dump could not be
  taken in a battle (the L+R+SQUARE poke does not reach the battle's pad reads). Still to check: a dump/screenshot
  pair against the reference at the same camera, camera sweeps and a Persona summon.
- Seen meanwhile: `mesh builds` 1-2 every frame in this battle (mesh cache churn, also in the reference).

### b538 runs of 8: picture checks and the per-frame mesh builds

- GE dumps on the PSP (user's L+R+SQUARE): the Teddie dialogue, a Persona summon, an attack (`ge_0054`-`0056`).
  `tools/ge_dump_tris.py`: no vertex behind the camera or non-finite, and no triangle beyond the guard window in any of
  the three (the widest boxes end at -1680..2160 px, the 8x band: the cut output). Screens: floor, walls, pillars and
  the summon look right. The cut triangles come from the same s16 positions and the same matrix as the prepared ones,
  so cut and uncut neighbours share their vertices exactly. Not done yet: the same frame against the reference pack.
- The hitch log's "mesh builds 1-2" a frame in this battle are mesh cache rebuilds whose only changed input is the
  material colour (`churn material`): steady state 1 mesh of 21 vertices a frame (a stage piece with an animated
  material colour baked into its CPU-lit vertices), during summons and effects up to 7 meshes / 5,471 vertices a frame.
  Estimated cost: tens of microseconds a frame steady, a few ms in effect frames; not measured with the profiler yet.
  Nothing changed for it.

## b543: what the CPU path of crossing runs costs (measured before changing it)

`p4_world_clip_stats` (b543, [static_world.h](../port/static_world.h)): timed phases of the crossing runs (system clock,
wall time incl. preemption and ~1 us a timestamp), PSP, the Heaven battle with three angel Shadows (b543 = b542 +
the counters; b543 also decodes each vertex of a run once instead of once per triangle). Per drawn frame
(per-256-frame sums / 256), mode 1, two windows:

| Phase | ms a frame |
|---|---|
| batch walk without cut runs (box classification of ~390 runs, range commands) | 1.56-1.61 |
| decode of the crossing runs' vertices to float (uv, colour, normal, position) | 1.01-1.04 |
| transform and outcodes | 0.74-0.76 |
| triangles actually cut (clip_triangle_guard_fast with planes) | 0.04 |
| safe triangles through the clipper and copied out as float | 1.59-1.64 |
| writeback and draw words | 0.18-0.19 |

Counts per frame: 91 crossing runs; **71 of them hold no triangle that needs cutting** (only safe or culled
triangles), **1 run** holds a cut triangle; 1,842 vertices decoded, 1,646 triangles walked. (b543's log line was cut
off after these; b544 prints the counts on their own line.) The light clock profiler books the same section (gclip,
91 calls) at ~6.5 ms a frame. Mode 2 (each box classified twice) moved every phase, not only the walk: the wall-clock
phases are too noisy to price the box test alone.

So the clipper itself (0.04 ms) is not the cost: decoding all attributes before knowing a triangle needs them, and
pushing safe triangles through the clipper and a float copy, are (~3.4 ms of ~5 ms). The packed vertices of a run
that needs no cut could go to the GE as they are (as reVC draws kept triangles from the original buffer); culling is
off for these draws, so a strip may also be split at any triangle without caring about winding.

## b544: crossing runs classified by position, safe triangles drawn from the packet

`p4_world_raw` 1 (b544, [static_world.h](../port/static_world.h) `static_world_raw`; 0 = b543): a crossing run's
positions only are transformed and classified; triangles with no corner behind the near plane that are wholly inside
the guard band, or wholly outside one of its sides or of the screen, go to the GE from the packed vertices (a PRIM over
the run's own stretch: a strip may start at any triangle, culling is off); triangles crossing the near plane or a guard
side are decoded and cut on the CPU in place; triangles wholly behind the near plane are skipped. A run that is all raw
continues the open PRIM range.

PSP, b544, profiler and hitch log off, a random Heaven battle (a large knight Shadow and two smaller ones), windows
`p4_world_raw` 1, 0, 1 (steady windows):

| `p4_world_raw` | Frame | Per frame |
|---|---|---|
| 1 | 44.0-44.4 ms | 25 crossing runs drawn whole from the packet, 122 raw stretches (1,165 triangles), 61 triangles through the CPU, 395 skipped behind near |
| 0 (b543) | 45.7-46.6 ms | 101 crossing runs decoded: 1,860 triangles walked, 3 actually cut, 1,032 float vertices written |
| 1 | 44.6-45.6 ms | |

- About **1.5 ms a frame** saved; the GE command words grew by ~270 a frame (the raw stretches' VTYPE/BASE/VADDR/PRIM).
- 61 triangles a frame still go through the CPU: those with a corner behind the near plane (b543 culled some of them
  first by the screen test; b544 does not trust that test for corners behind the camera).
- Pictures (screenshots, the same battle, `p4_world_raw` 1/0/1 back to back): the differences between 1 and 0 are the
  animated characters and the rotating menu ring, as between two shots with 1; no stage geometry missing or changed.
  A GE dump in a battle needs the user's L+R+SQUARE (the pad pokes do not reach battle reads).

## b553: what a world packet costs per frame (PSP, before changing it)

Baseline b552 code; b553 adds only the diagnostic `p4_world_prof` (default 0: system-clock phases of `static_pack_try`
on the field's direct path, and a reason code for the geometries that take RenderWare's body). PSP at 333 MHz, the
tank Shadow battle (`psp_scene.py battle 578` from Heaven's 9th floor: EM08D), pack `f2w8.bin` on the stick (F2xx
arenas in world form, **runs of 8**), `p4_world_pack 1`, `p4_world_raw 1`, profiler and hitch log off. Frames 43.7-43.9
ms in every arm (`p4_world_prof` 0/1/1/0): the timers cost no visible frame time.

Counts per frame: 13-18 world-packet draws, **all crossing the band** (`whole calls 0`: no packet ever takes its
recorded CALL), 225-300 runs, 46-51 merged ranges, 67 crossing runs, 70 triangles cut on the CPU, 159 skipped behind
near, 715 list words.

| Phase (per frame) | ms | |
|---|---|---|
| cache: group service, index, bind, material checks | 0.12-0.18 | |
| matrix (`guard_matrix_cached`) and the whole-model box | 0.29-0.38 | |
| **run lists** (`static_world_lists`) | **4.1-5.8** | box walk + range words ~35% (2.0 ms with `p4_world_clip_stats 1`), **crossing runs ~65% (~3.7 ms: 67 runs, ~56 us each)** |
| state setup (`mesh_state`, `sl_model`, texscale) | 0.59-0.78 | the same every frame for a crossing packet |
| per-mesh loop (mask, raster bind, `draw_mesh_vertices` with the run lists) | 0.64-0.86 | the same every frame |
| tail (keep, touch, counters) | 0.13-0.18 | |

Rebuilt every frame though unchanged: a crossing packet never records its list, so its state setup and per-mesh
material words (~1.3 ms a frame here) are emitted again every frame; only the run lists really change with the
camera. The static lists (b258) record state + CALL once and replay one CALL.

Still drawn through RenderWare's body (`world direct not kept: none`, 3.5 ms a frame of body time):

| Geometry | Vertices / meshes / flags | Body time a frame | Reason (`pack`) |
|---|---|---|---|
| 4 arena pieces | 1,760-2,731 / 8-10 / 0x77 (lit, not prelit) | 0.40-0.55 ms each, ~1.9 ms together | 99: the body never reaches `sl_try` (taken earlier: memo, instance batch or an earlier exit; to tag next) |
| v576 x4, v98 x3, v38 x2 a frame | small, 0x7f (prelit) | ~0.8 ms together | 0: drawn by the pack's local entries, not learned by the direct path |

Compared with reVC ([revc_reference.md](revc_reference.md)): reVC tests up to 64 grid-cell boxes per atomic (shared by
all its meshes, none cached between frames) instead of our per-run boxes, draws kept triangles indexed from the
original buffer and cuts the rest, near included, on the CPU. b537's replay: its grid cut tested triangles 575 -> 414.

Not to repeat: GE triangles with a corner behind the eye (b101 `p4_guard_near_ge`: holes). Not yet tried for world
packets: the mesh guard's `gnear` rule (cut only at the four band planes, the GE clips the near plane): the raw path
sends every triangle with a corner behind near to the CPU (`or_ & 1`).

Candidates, by measured size: (1) the crossing runs' per-vertex work (3.7 ms): split it first (transform/outcodes vs
the 70 CPU-cut triangles) before choosing between `gnear` classification and cheaper outcodes; (2) the RenderWare
fallbacks (3.5 ms): tag where the four big lit pieces leave before `sl_try`; (3) record a crossing packet's state and
mesh words once, with the per-frame run lists reached through patched CALLs (~1.3 ms); (4) the box walk (2.0 ms):
fewer boxes (reVC-style cells per atomic) or a cheaper box test.

## b554-b559: RenderWare fallbacks, recorded crossing packets, group boxes (PSP)

Reproducible scene from b554 on: save 3 -> Junes (`psp_scene.py field 9 4`) -> `battle 578` (tank Shadow EM08D, arena
`F240_001`; the launcher refuses battles from a dungeon floor; random Heaven battles use `F244_001`). Session script
`junes_tank.sh`. Profiler and hitch log off; arms interleaved, steady windows.

**Who takes RenderWare's body in the world passes** (b554 `sp_why` tags at every exit before and inside `sl_try` /
`static_pack_try`, shown as `pack N` in `world direct top`):

- The four "large lit arena pieces" of b553 (1,760-2,731 vertices, 8-10 meshes, flags 0x77) are the **party's skinned
  bodies** (code 98: past the env test, no list path, which only skinned geometry reaches: `sl_memo_try` and `sl_try`
  are both behind `!skinned`). Same four in F240 and F244. Not world geometry: ~1.9 ms a frame of character drawing.
- Code 30: three small MatFX env-mapped arena pieces (v14-v20) take no list by design (the env pass follows right
  after), ~0.17 ms each.
- b555 `p4_world_learn_out` (a packet whose own box says out while RenderWare's sphere says visible is learned as
  `WD_PACK`): the case did not occur in the test windows; 48.57 vs 48.54 ms; off.

**`p4_world_keep` (b556-b558, on):** a crossing packet's state and material words recorded once (as b531 records a whole
draw, model matrix outside), three copies (frame % 3), each frame only the run-list CALLs patched (a mesh CALLs its
list twice: the two GS alpha passes; a mesh without runs CALLs its own RET). b557: 3,060 replays of 3,280 draws, 15
records, 0 refused; state + meshes + tail phases 293 k -> 130 k us per 256 frames. Frame: **49.00 -> 48.17 ms
(-0.83 ms)**, six interleaved arms. Picture (frozen animation, keep 1 vs 0): only the rotating UI ring differs.

**`p4_world_groups` (b558, removed):** every 4/8/16 runs of a mesh under one box (inside: no run tests; outside: skip;
crossing: per run). Same verdicts by construction. 48.32 (0) vs 48.33 (8), 48.54 (16), 48.55 (4) ms: no gain. No
group is ever wholly inside here (the arena near the camera always crosses the band); outside groups save ~87 box
tests a frame (~0.1 ms). The box tests are not the run walk's cost; the crossing runs' per-vertex work (3.7 ms) is the
remaining target.

## b560-b561: crossing runs split, VFPU positions (PSP)

Tank battle (arena F240), b560. `p4_world_clip_stats 1` now splits the crossing runs (`world raw us` line), per frame
(timers on, scalar): run walk 1.80 ms, **position loop 1.65 ms** (~1,316 vertices: s16 decode, packed projection,
outcodes), triangle classification and raw words 0.41 ms, **CPU cut 1.13 ms** (53 triangles, ~21 us each).

`p4_world_raw_vfpu` (b561: on): the position loop as `guard_vfpu` (lh + mtv + `vi2f.t ..., 15` = x / 32768 exactly,
vtfm4 by the packed projection and the band planes, bit 0 w < near as an integer compare). Check mode 2: **0 outcode and
0 screen-flag differences in 336,812 vertices**. Interleaved, timers off: 47.84 -> **47.15 ms (-0.7 ms)**.

Measurement note (2026-11-30): `hwperf` counts every present, including ticks frameskip leaves undrawn; the on-screen
FPS overlay (`fps_tenths`) counts presented frames. Within one build an A/B by `hwperf` holds; across builds compare the
overlay. The hitch log (`p4_hitch_ms` 50) cost 15.2 vs 21.0 FPS on screen in this battle; it is off by default now.
b1402 (11-18) in the same battle: 56.7 ms, 17.6 FPS on screen; b560 with the hitch log off: 21.0 FPS.

Next for the cut (1.13 ms): the mesh guard's `gnear` rule (validated on the PSP for meshes since b101: corners behind
near but in front of the eye go to the GE, which clips near; corners behind the eye always fail a band plane and are cut)
applied to world runs, as an A/B with a picture check near the camera.
## b594: packed outcodes, VFPU boxes, near rule (replay only, PSP A/B pending)

Four independent switches in [static_world.h](../port/static_world.h), all 0 (b593's path): `p4_world_codes`,
`p4_world_box_vfpu`, `p4_world_gnear` (needs `codes`), `p4_world_wb`. Mode 2 of the first two counts differences
against the FPU (`world fast` log line). Not run on a PSP yet: no time is claimed.

`tools/guard_rules.py` replays the battle 512 recording (b536, every 3rd frame, runs of 8) with float32 rules against
exact float64 geometry:

```
600 frames, 21 geometries, runs of 8; per frame (BAD_*: totals over all frames)
                             b593              box        box+codes  box+codes+gnear
runs                        883.7            883.7            883.7            883.7
runs_out                    514.0            514.9            514.9            514.9
runs_crossing                72.1             71.2             71.2             71.2
vertices                   1046.6           1035.6           1035.6           1035.6
runs_all_raw                 20.9             20.9             17.8             17.8
runs_wholly_out               0.0              0.0              7.3              7.3
raw                         420.7            420.7            385.2            385.2
cut                          88.2             84.5              6.4              6.4
BAD_skipped                   0.0              0.0              0.0              0.0
BAD_raw                       0.0              0.0              0.0              0.0
```

- The CPU cut was mostly wasted: b544 cuts every triangle with a corner behind near unless all are, although most of
  them are wholly outside one screen or band plane. Those tests are homogeneous half spaces, right for corners behind
  the eye too, so `p4_world_codes` skips them: 88 -> 6.4 cut triangles a frame. b560 measured ~21 us a cut triangle
  (53 a frame, 1.13 ms in the tank battle).
- `p4_world_gnear` changes nothing in this recording: the near-crossing triangles left also have a corner behind the
  eye, which always fails a band plane. Expect nothing from it in battle.
- Boxes: the same verdicts but for ~1 run a frame; the gain, if any, is the box arithmetic's time.
- The replay walks world-space rows of the recorded stage, not the tank arena F240.

PSP A/B to run (tank battle 578): check arms first (`codes=2`, `box_vfpu=2`: differences 0), then `codes`, `box_vfpu`,
`wb`, `gnear` one at a time, interleaved with base, then all; picture pairs with the animation frozen.

## b595-b597: PSP validation

Real PSP, 333 MHz, tank battle 578 (arena F240) unless said, hitch log off, boots after `reset`
(`stack=bebfcb8`). `p4_world_codes` and `p4_world_box_vfpu` are on by default since b597.

**Correctness.** Mode 2 of each switch, counts of one 256-frame window:

| Check | Tank battle | Battle 512 |
|---|---|---|
| packed codes against the FPU | 535,552, 0 differences | 606,208, 0 |
| box verdicts (out / edge / clip, FPU against VFPU) | 120,576, 0 off the diagonal | 103,168, 0 |
| cut vertices, RAM against cache after the one writeback (`p4_world_wb` 2) | 224,256 words, 0 | 162,816 words, 0 |

- The same check with the writeback left until after the comparison (`p4_world_wb` 3) counts 2,595 differing words: the
  check can fail. The order in the code: `static_world_lists` writes back before it returns, the caller then writes the
  CALLs to those lists, and the stall address moves after that.
- Pictures with the animation frozen: `codes`, `box_vfpu` and `wb` alone each have 0 differing pixels against a base
  shot of the same grain phase, outside the rotating UI ring and the FPS digits, which were masked. The battle's
  full-screen grain has several random phases; two base shots of different phases differ in about 8,200 pixels. Codes +
  boxes, and all four, differ from base only in the ring and the digits.
- The camera was still in both battles (the counts repeat from window to window). A moving camera was covered only by the
  battle 512 replay (b594), which models the rules, not the VFPU code.

**Time, unprofiled** (b596, 3 rounds, the second in reverse order, 4 windows an arm, mean ms a frame; GE wait 0.04-0.05
in every arm). `gnear` needs `codes`, so there are 12 combinations:

| Arm | Frame | Against base |
|---|---:|---:|
| base | 45.15 | |
| `codes` | 43.28 | -1.87 |
| `codes` + `gnear` | 43.19 | -1.96 |
| `box` | 43.16 | -1.99 |
| `wb` | 45.05 | -0.10 |
| `codes` + `wb` | 43.17 | -1.99 |
| `codes` + `gnear` + `wb` | 43.31 | -1.84 |
| `box` + `wb` | 43.26 | -1.89 |
| `codes` + `box` | 42.10 | **-3.05** |
| `codes` + `gnear` + `box` | 41.97 | -3.18 |
| `codes` + `box` + `wb` | 41.95 | -3.20 |
| all four | 41.96 | -3.19 |

An arm's three rounds lie within 0.3 ms. The two gains do not add up fully (-3.86 alone, -3.05 together). `gnear` and `wb`
change nothing beyond that spread: off.

**Build against build**, 3 arms each: b593 44.38 / 44.29 / 44.30, b597 42.03 / 41.90 / 42.02: **-2.3 ms**. That is the gain
to quote: b596 with the switches off was ~0.8 ms slower than b593; why was not looked into.

**Phases** (`p4_world_clip_stats` 1, one arm each, ms a frame, timers included):

| | base | `codes` | `box` | `wb` |
|---|---:|---:|---:|---:|
| positions and outcodes | 1.68 | 0.87 | 1.71 | 1.69 |
| triangle classification, words | 0.54 | 0.48 | 0.56 | 0.54 |
| CPU cut (without writeback) | 1.84 | 0.88 | 1.86 | 1.82 |
| cache writeback | 0.05 (25 calls) | 0.03 (14) | 0.05 (25) | 0.01 (3) |
| box walk | 2.78 | 2.97 | 0.85 | 2.82 |
| triangles to the CPU cut | 53 | 22 | 53 | 53 |

**Memory stall** (`profmode t`, one arm each; do not compare with the numbers above), OT 0x05, ms a frame:

| | base | `codes` | `box` | `codes` + `box` | `wb` |
|---|---:|---:|---:|---:|---:|
| `gclip` CPU / stall | 3.60 / 0.57 | 2.00 / 0.59 | 3.62 / 0.59 | 2.12 / 0.70 | 3.56 / 0.54 |
| `wemit` CPU / stall | 7.50 / 1.69 | 6.05 / 1.80 | 5.58 / 1.74 | 4.29 / 2.07 | 7.53 / 1.68 |
| mainDraw CPU / stall | 44.0 / 21.2 | 42.8 / 21.5 | 42.1 / 21.4 | 40.2 / 21.5 | 44.0 / 21.2 |

The gain is computation; the memory stall did not fall. The second profiled round is void: the battle ended during it
(back to Junes, no exception in the log; cause not known).

**Battle 512** (frames held at ~33.6 ms): `hwperf` CPU 24.6 ms with both on, 31.2 off, two arms each. `cpu_us` also counts
skipped ticks, so the difference is not the cost of the draw work alone.

## b598-b600: moving camera, and the b593 difference

**Moving camera** (b598, check modes on; the tank battle's intro flight, then three ordered attacks; the last won the battle).
The counts differ from window to window, unlike the still camera of b596-b597:

| Window | codes against the FPU | boxes: rows by FPU, columns by VFPU (out / edge / clip) | cut vertices after the writeback |
|---|---|---|---|
| intro | 510,957, 0 differ | 116,496: out 73,961 / 2 / 0; edge 0 / 18,331 / 1; clip 0 / 0 / 24,201 | 191,136 words, 0 differ |
| attack | 467,215, 0 differ | 99,681: out 64,499 / 11 / 8; edge 0 / 12,933 / 1; clip 0 / 0 / 22,229 | 398,334 words, 0 differ |

Every box disagreement keeps more than the FPU did (a culled box kept, an edge box sent to the clipper); none drops a box the
FPU kept and none leaves one that needs the clipper uncut. Pictures of the moving camera were not compared (the frames
differ in time). A camera recording of the intro exists (`b598/camlog_a.bin`, 221 moving frames, 2 cuts); the one of the
attacks was not read back.

**b593 against b600**, fresh `reset` boots, tank battle, 3 rounds each: b593 44.15 / 44.03 / 44.20; b600 switches off 45.55 /
45.57 / 45.55, on 41.67 / 41.68 / 41.71. So the new path is 2.4 ms faster than b593, and b600's *off* path 1.4 ms slower.
Moving b561's classification out of the active function (b598) did not remove that: the off path was already ~0.8 ms slower
in b596, and the cause is unknown (the code layout changed around it). b594 and b597 were not rerun.

## b896-b897: the guard's cost sits in the pack: tight boxes, a rule for short edges, compact groups

`tools/guard_compare.py` replays recorded cameras (`p4_camlog`, b896: a moving model no longer fills its table) over ways to
spare the CPU cut and checks every triangle sent uncut in float64. Recorded in PPSSPP: RUSH 578 (1,000 frames), battle 518
(1,000), Heaven running (700). Junes standing has no guarded packet. **Counts are offline, "est." is those counts times the
PSP's phases of b597** (1.8 us a box, 4 us a run looked at, 0.42 us a vertex, 30 us a cut triangle), not a measurement.

| RUSH 578, a frame | runs | looked at | vertices | cut | list words | GE vertices | est. ms |
|---|---|---|---|---|---|---|---|
| runs of 8, as b895 | 854 | 138 | 3,413 | 2.0 | 1,321 | 4,609 | 3.58 |
| + short edges, near plane only (`p4_guard_safe`'s bound) | 854 | 138 | 3,413 | 2.0 | 1,321 | 4,609 | 3.58 |
| + short edges with the run's own depth | 854 | 83 | 1,985 | 2.0 | 1,165 | 4,685 | 2.76 |
| runs of 16 | 429 | 107 | 4,956 | 2.4 | 1,306 | 5,987 | 3.35 |
| tight boxes | 854 | 86 | 2,150 | 1.8 | 1,118 | 3,768 | 2.84 |
| **tight boxes + short edges (b897)** | 854 | 53 | 1,315 | 1.8 | 1,023 | 3,797 | **2.36** |
| compact groups of 8 (every mesh) | 855 | 6.4 | 117 | 1.3 | 159 | 2,089 | 1.65 |
| compact groups of 16 | 466 | 22 | 923 | 1.6 | 246 | 3,609 | 1.36 |

| est. ms (looked at, cut) | b895 | b897 | compact groups of 8 | floor halved to 2,000, groups of 8 |
|---|---|---|---|---|
| battle 518 | 0.80 (23, 0) | 0.70 (15, 0) | 0.50 (0, 0) | |
| Heaven, running | 3.08 (93, 41) | 2.93 (83, 41) | 2.29 (33, 37) | 2.55 (21, 6) |

- **The retail strips are the cause.** They hop between far pieces (F240: 2.99 vertices a triangle), and a run's box took in the
  vertices of the zero-area triangles that make the hop. Leaving those out costs nothing and changes nothing drawn.
- **Edge length alone is weak where the camera stands on the geometry.** Heaven cuts its floor and nothing else: 80 different
  triangles, edges of 3,000-5,000 units, against 251 that are safe at any depth. In F240 no floor is cut, only walls and slopes.
- **Splitting the floor** takes Heaven's cuts from 41 to 6 a frame, but the runs from 409 to 1,171 and the GE's vertices from 2,373 to
  8,683. To 1,000 units: 3,823 runs, 7.0 ms. Compact groups alone are cheaper. Not built.
- **Reuse with a margin, as FlatOut**: one camera widened 1.5 times, polygons cut at 4 w, would still be rebuilt in 30-44% of
  the frames that move in Heaven and 37-58% in RUSH; at every second tick, nearer to the PSP's 18 FPS, 57-90% and 57-74%. Not built.
- **Spared cuts by the GE's own near clip**: in Heaven 2.5 of 34 cut triangles a frame would fit its window; in RUSH 4.5 of 7. Not built.
- Compact groups that never let a triangle pass one it may blend with: 1,646 runs in RUSH, 3.5 ms: worse than b897. Better only on
  flat translucent meshes (Heaven 2.63).

### Why a run with short edges needs no cut

P is a visible point of a triangle (|x_P| <= w_P, |y_P| <= w_P), Q any point of it, D = Q - P in model space, so |D| <= L, the
run's longest edge. cx, cy, cw are the x, y, w columns of model * view * projection without the translation. x and w are
linear in the position:

    x_Q - w_Q = (x_P - w_P) + D . (cx - cw) <= 0 + L |cx - cw|

and the same for -x (|cx + cw|), y and -y. With K the largest of the four lengths and w_Q >= W, the least depth of the run's box:

    |x_Q / w_Q|, |y_Q / w_Q|  <=  1 + L K / W  <=  8    when    L K <= 7 W

- 8 is today's band, inside the GE's window (8.53 by 15.06 for 480x272 at offset 2048). K is taken from the matrix of the draw:
  it holds the FOV, the aspect and the model's scale, so nothing is assumed about them.
- **Height** (the GE misdraws a triangle taller than ~2,730 px): two points on different sides of the axis are at most
  sy |dY| / W <= L K / W <= 7 apart, 7 x 136 = 952 px; on one side of it at most 15.06 x 136 = 2,048 px.
- **A triangle with no visible point** may leave the window; the GE then drops it whole, and nothing of it shows.
- **Near plane**: only runs whose box lies wholly in front of it pass, so nothing rests on the GE's near clip.
- `p4_guard_safe` (b743) is the same bound with W = near for a whole geometry: it passes nothing here. The run's own depth is
  what makes it work.
- Checked on every triangle passed in the three recordings: 0 outside the window, the farthest at 5.4.

### What was built

- [psp_static_pack.py](../tools/psp_static_pack.py) `window_bounds`: the box of what shows, and the longest edge in the top 13 bits of
  the run's command word. The pack's size, vertices and order are as before. Older builds refuse such entries (they draw through
  RenderWare); older packs work as before in b897 (edge 0: not known). **The pack has to be made again to gain.**
- [static_world.h](../port/static_world.h) `sw_reach`, `sw_boxes_vfpu`: one compare for a run that crosses. No switch: the A/B is the two packs.
- `--regroup`: compact groups (`compact_groups`) for each mesh whose new strip is at most 1.1 times the retail one. The order
  inside a mesh changes; since b898 not for the triangles that need it (last section). **Off** until the PSP has measured it.

PPSSPP, b897, RUSH 578, a window: runs looked at 33,784-33,876 -> 14,389-14,480 (-57%), 6,370-6,938 spared by the edge. Pictures (Heaven,
Junes, the menu of 578; five or six shots each, pixels that differ in every pair): no more than between two runs with the old
pack. PPSSPP draws triangles that leave the window, so the pictures do not check the rule; the float64 replay does.
**Every mesh in compact groups, no order kept (`build/pack896_group`), in the same runs**: runs looked at in RUSH 33,800 -> 2,820-2,873 a window (-92%), PRIM ranges 16,400 -> 8,200-8,500, the pack +0.9%
(vertices +1.1% over the disc). The pictures differ a little where translucent triangles of one mesh overlap: the flowers in
Heaven (136 pixels of 130,560 by more than 8, at most 56 of 255; between two old runs 9), the panes in Junes (127; 26), the
battle (148, mostly the party; 88). No difference is visible side by side.

### Only the opaque meshes, and groups that grow

| est. ms a frame (runs looked at) | b897 | opaque meshes only | every mesh | every mesh, up to 32 while the box is <= 800 |
|---|---|---|---|---|
| RUSH 578 (12% of the strips opaque) | 2.36 (53) | 2.35 (53) | 1.65 (7) | 1.64 (6) |
| battle 518 (98%) | 0.70 (15) | 0.55 (4) | 0.55 (4) | 0.55 (4) |
| Heaven, running (50%) | 2.93 (83) | 2.92 (83) | 2.50 (59) | 2.49 (59) |

- **Opaque only gives nothing in RUSH 578**: 9 of the arena's 11 meshes fade by vertex alpha.
- **Growing groups are not worth it** (limits 100-800 units: at most 1%). `compact_groups` already closes a group early when its
  box would grow; what is left apart after that is apart in the scene. Larger fixed groups cost the GE 40-140% more vertices.

## b898: which triangles need their drawing order

Asked: do the arenas need a rule of their own, or can the mesh's states say what may be regrouped? They can, but not alone. A
see-through mesh is not order-bound as a whole: only some pairs of its triangles are. [psp_order.py](../tools/psp_order.py) finds
the pairs from the states, the alpha and the geometry, and `--regroup` keeps the order of those pairs in every mesh. No place names.

### The states a mesh is drawn with

The game puts an atomic in a bucket by the highest ranked `per3MatAlpha` of its materials (`sdkClumpCollectMaterialFlags`, rank
table 0x712530) and `movieNativeDrawPass1-3` set the states of a bucket ([world_direct.h](../port/world_direct.h) `wd_pass1-3`).
Meshes and triangles: every static mesh of `FIELD/PACK`, arenas included (`python tools/psp_order.py`).

| `per3MatAlpha` | blend | alpha test, GE scale | depth write | meshes | see-through | with pairs that need their order | triangles | in such pairs |
|---|---|---|---|---:|---:|---:|---:|---:|
| 0 | over | 254, under it colour only | yes | 11,790 | 344 | 529 | 1,113,532 | 17,443 |
| 1 | over | 254, under it colour only | yes | 238 | 128 | 38 | 18,077 | 3,037 |
| 7 | over | 254 | no | 200 | 196 | 101 | 24,799 | 20,789 |
| 8 | over | 190, under it colour only | yes | 1,536 | 1,050 | 568 | 111,218 | 60,983 |
| 5 | over | 190, under it colour only | yes | 1,290 | 1,157 | 658 | 103,434 | 79,549 |
| 6 | over | 190, under it RGB only | yes | 50 | 25 | 11 | 3,782 | 876 |
| 9 | over | 254 | no | 3 | 3 | 2 | 213 | 171 |
| 2 | over | 254 | while a material is at 255 | 1,334 | 939 | 668 | 112,628 | 96,091 |
| 4 | subtract | colour only | no | 61 | 61 | 0 | 1,505 | 0 |
| 3 | add | colour only | no | 827 | 762 | 0 | 45,680 | 0 |

**2,575 of 17,329 meshes (15%) hold a pair that needs its order**; 278,939 of 1,534,868 triangles (18%) are in one. 2 is counted as
without depth write, its fading state.

**Checked in the game** (PPSSPP, `p4_camlog` version 2 writes ALPHA_1, TEST_1, depth test and write, cull mode, material alpha of
every atomic): 20 town fields, Heaven, 11 other dungeon floors, field 24, battles 518 and 578. 7,673 of 7,699 draws of field geometry
have the states of the table, cull mode always back. The other 26: a prop of F006_001 drawn additive (20), a geometry that another
file has with other materials (3), and three draws of something fading, without depth write. Not visited: fields 25, 29, 30.

### When a pair needs its order

`draw_tested` ([guard.h](../port/guard.h)) draws a mesh with depth write twice: all pixels at or over the reference with depth, then
all under it without. So what is opaque is settled by the depth test, whatever the order. What is left:

- **add, subtract**: never;
- **reference 254**: two see-through triangles;
- **reference 190**: also a pixel from 190 to 253 (it blends, and is in the depth buffer) against any other;
- **no depth write**: any two;
- **two that lie on each other in one plane** (within 0.5 unit): always, the depth test cannot tell them apart.

And one must be able to lie over the other: seen from its front, triangle i can cover j only when j has a corner behind i's plane
and i has one in front of j's. That holds for every eye, so nothing is assumed about the camera. Faces drawn from both sides
(`flags & 0x2c == 0x24`): any two not in one plane. Not counted: the filtered rim, a texel wide, of a cut-out texture at 254.

### Heaven and arena 578

- **Heaven (F028_002)**: the clouds (5 and 8), the light shafts and stars (3) hold no such pair: free. **Leaves, flowers, ivy and
  wood (5 and 2) need it**: both orders drawn by a software rasteriser over the recorded camera differ in up to 53 pixels a
  frame by more than 8 levels, at most 77. So regrouping every mesh without a look at its pairs (b896) was wrong there.
- **Arena 578 (F240_001), its 9 see-through meshes**: the light 0.0 is additive: free. The four columns (1.0, 1.1, 2.0, 2.1): cut-out
  rims, and see-through only at the tops, 8,400-9,100 units up: 96 to 1,888 pairs. The four backdrops (4-7, vertex alpha 0-252):
  2% of their triangle pairs, and none for an eye inside the arena, where the battle camera stays. Drawn both ways over 25 frames
  of RUSH: at most 0.2 pixels a frame differ, backdrops 0. So the arena rule of b897 was harmless in 578, but not proven:
  that rule (`01351be`) could have swapped needed pairs in 112 arena meshes and 690 field meshes, and left 2,922 free ones as they were.

### What it gives

| est. ms a frame | b897 | arenas whole, fields opaque (the first `--regroup`) | **pairs (b898)** | no order kept |
|---|---|---|---|---|
| RUSH 578 | 2.36 | 1.66 | **1.85** | 1.66 |
| Heaven, running | 2.93 | 2.92 | **2.50** | 2.50 |
| battle 518 | 0.70 | 0.55 | **0.55** | 0.55 |

- RUSH pays for the columns and backdrops: 960 runs instead of 854. Looked at: 6 a frame in both.
- The builder checks each mesh: the same triangles, every pair in its order (`keeps_order`), at most 1.1 times the strip; else the
  retail strip stays. Strip vertices a triangle: arenas 2.07 -> 2.10, fields 2.07 -> 2.09; the pack +1.1%.
- PPSSPP, the runs of above, `build/pack898_order`: runs looked at in RUSH 33,800 -> 3,010-3,050 a window (-91%), PRIM ranges 17,000 ->
  8,500-8,600. **Pictures: no more than between two runs with the old pack** (Heaven 0 pixels of 130,560 by more than 8, Junes
  24 against 26, battle 90 against 88; no order kept: 136, 127, 148).
- **The default since 2026-12-24** (`--no-regroup` for the old order), in the players' builder too: the search is in C
  (`tools/order_pairs.c`, in `p4meshopt.dll`), no numpy. All 31,558 static meshes, 55.7 M pairs: the same as the numpy version's, and
  the pack the same bytes as `pack898_order`. It takes 59 s instead of 271 (6 cores; 30 without the new order).
- **Limit**: a prop that fades by its material at run time loses the depth write for that moment; then all its pairs count, and only
  category 2 is built for that. Three such draws in all the recordings. Arena 578 from its first frame into RUSH (PPSSPP, 1,800
  frames): the alpha of its materials never changes, the depth write stays on, so nothing solid there can turn see-through.

### On the PSP (2026-12-24, light build b897, 333 MHz, one EBOOT, only the pack changed)

RUSH 578, the drawn tick (`hwft d`, only the frames of the fight), ms:

| pack | fights | median | mean | P95 | P99 |
|---|---|---|---|---|---|
| `allfields_b843` | 2 | 39.25, 39.25 | 40.7 | 50.25 | 76.75 |
| `pack897_arenas` | 2 | 37.75, 37.25 | 39.1 | 48.75 | 74.75 |
| **`pack898_order`** | 1 | **37.75** | 38.8 | 47.75 | 66.75 |

- **RUSH: -1.5 ms by the median, -1.9 by the mean**, as the replay said (2 ms). Repeated fights differ by 0.5 ms at most. `arenas`
  and `order` cannot be told apart here.
- **Heaven: only `order` gains**, 0.7-0.8 ms by the mean (0.5-1.0 by the median); `tight` and `arenas` nothing.
- **Junes: `tight` and `arenas` change nothing**; `order` does not lose there either (below).
- Picture: the arena as before by eye, RUSH with Seal Bomb's dimming shows nothing see-through.
- **b899 with the skins in the same pack** (`psp_skin_pack.py` on `pack898_order`, one run each): RUSH 36.75 ms median, 38.2 mean, P95
  47.25, P99 69.75; Junes standing 27.75 median, 28.1 mean, P95 28.75, P99 32.25 (29.9 FPS), against 28.75, 28.9, 29.25, 45.75 for
  b897 with `allfields_b843`. Build and pack changed together, so the last 1 ms belongs to neither by name. No fault in the pictures.
- Not run: `tight` alone in RUSH, other dimming skills.
