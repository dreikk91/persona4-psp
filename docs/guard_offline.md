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
