# Absurd bounding spheres: the Junes food court event (b700-b706)

Branch `perf-alpha-pack`, builds b700-b706 (b700 = b632's source rebuilt here with `P4_PGO=use`, the baseline).
Scene: the Junes food court dialogue, event 164 sub 1 (04/17, Yosuke with the replica sword). How to reach it on the
PSP: `ev164.sh N` in the session folder (Heaven, then `field 9 4 0`, then `event 164 1`; an event request is refused
from a dungeon floor or while another event runs).

## What was slow

b632 (and b604, b628 before it) ran this scene at 13-14 FPS: frame 72.9-82.7 ms, all of it CPU, GE wait 0.05 ms.

| build (hwdbg) | frame | CPU | GE wait |
|---|---|---|---|
| b604 | 82.7 ms | 82.6 | 0.05 |
| b628 | 74.9 ms | 74.7 | 0.05 |
| b632 | 72.9 ms | 72.7 | 0.05 |

The counters of a 256-frame window (b632/b700) pointed at two geometries:

- `world direct top none: geometry v478 ... calls 6912 us 7607582 ... pack 15`: 27 copies a frame, ~1 ms each (profiled).
  It is a chair (478 vertices, 845 indices; texture `f009_001_table`, alpha 0..255); 16 are on the screen, each drawn
  twice (the alpha-test pass with depth writes and the AFAIL pass without).
- `geometry v16 ... calls 6400 ... pack 8`: a 16-vertex prop, 25 copies a frame, ~0.3 ms each.
- `static guard lists ... not ready 6656`, `static no-list draws ... guard 6656`: their static lists were recorded and
  refused every other frame because the guard path had cut them (`sl_gbad`); RenderWare's body drew them in between.
- `static record time: 1496651 us` per 256 frames: ~5.8 ms a frame recording lists that were then thrown away.
- In the GE dump (`ge_0076`, the user's): 50 draws with float positions (vtype 0x11bf, mesh.h's guarded path), 25,950
  vertices, 700 KB a frame, 32 of them the chairs.

Thread profiler (profmode t, b700, one frame): `frame` 27.6 M cycles, of which `atomic` 13.5 M and inside it `asl`
(the static list attempt) 9.4 M with 2.3 M pipeline-stall cycles and 18.5 k i-cache misses. Vertex work (`mesh`,
`mgdraw`, `mhit`) was ~5.7 M: most of the cost was the recording, the guard classification and the result-cache misses
around the vertices, not the vertices themselves.

## Why

A one-shot trace (b701 `p4_guard_trace_nv` / `guard_trace_left`, poke both) of the chair's guard decision:

    TRACE guardsph guarded 1 box 1 ... sphere 148 -29713 -17603 r 2147483647 (x1000) ...

The chair's RenderWare bounding sphere (morph target 0) has a radius of 7.7e9 (bits 0x4fe64a7b); its vertices lie
within 57 units of the centre. The prop: 1.4e9 against 41 units. A sphere that large is never inside the guard band, so
every copy was "guarded": the CPU classified its triangles, cut nothing (`guard cut ... near 0 side 0 both 0`), and
the static list that would have replayed it was refused because a guarded draw's result depends on the view.
The static pack never got to try: the chair's plain pack entry is refused for its texture's alpha (`sp_why 15`,
local entries have no AFAIL pass) and the prop for its material alpha (`sp_why 8`); the static list was the path that
would have carried them, and the sphere stopped it.

The PS2 sends an atomic whose sphere crosses a view plane to its clipping VU code; there such a sphere costs nothing,
which is why the game could ship like this.

**Where the radius comes from.** Not the disc: `tools/psp_sphere_census.py` read all 28,033 one-target geometries of
the 9,192 files and found no radius near 1e6; the chair is `FIELD/RMD/M009_012.RMD` with centre (0.15, -29.71, -17.60)
(the same as at runtime) and radius **57.57**. The game's `mdlDoubleAtomicEntryW` (FUN_00477900, mdlManager.c) doubles
the morph target's radius and sets the atomic's interpolator flag 2, once for every atomic a model makes, and the
geometry is shared by the copies: 57.57 x 2^27 = 7.73e9 for 27 chairs, 41.9 x 2^25 = 1.4e9 for 25 props. A model with
one copy ends with twice its radius, which is what the game means (the many `farthest vertex 499/1000 of r` lines of
the b702 census are those). So any model placed 3 or more times carries 8x, 16x, ... its radius, not only these two;
only the ones with 20+ copies reach 1e6.

Census of the spheres seen while drawing (b702, `sphere loose` lines; Heaven, Junes West Entrance, the event): these
two are the only ones above 1e6.

## Fix (b703-b705): `p4_sphere_repair` 1

- b703 (`rwsky.c` `sphere_repair`): when an atomic is drawn and its geometry's sphere radius is not below 1e6 units
  (`SPHERE_ABSURD`; the largest true sphere seen is a ~20,000-unit sky dome), and the geometry has one morph target and
  no skin, the radius becomes the farthest vertex from the existing centre (+0.1%). The centre is kept: RenderWare sorts
  by it. Once a geometry; logged (`sphere repair: geometry ... -> 57`).
- b704: the atomic keeps its own copy of the sphere (`RpAtomic` +0x1c centre, +0x28 radius; read from the disassembly of
  `func_003bfae0`, RpAtomicGetWorldBoundingSphere), refreshed from the geometry only when interpolator flag 2 (+0x4c)
  is set. An atomic whose copy is still absurd while its geometry is not gets that flag (and private flag 1, its world
  sphere). 52 atomics marked once in the event.
- b705: world_direct's learned entries keep a world sphere taken when they were learned; one still absurd is taken
  again (`world direct sphere refresh`). None in the event (the chairs are not world entries).

No other path changes: the chairs now record their static lists (the body's own words, both alpha passes, as before)
and replay them; nothing new is drawn differently.

### Measured (real PSP, 333 MHz, profiling build, eDRAM extras off, FAST=1 SAMPLES=2 arms, same boot off then on)

| | frame | CPU | GE wait | overlay |
|---|---|---|---|---|
| b703 off | 75.48 ms | 75.34 | 0.05 | 12.8 FPS |
| b703 on | 33.75 / 33.62 | 28.07 / 27.87 | 5.60 / 5.67 | 29.0 |
| b705 off | 73.54 | 73.39 | 0.05 | |
| b705 on | 34.09 / 34.15 / 33.36 | 28.55 / 28.68 / 28.48 | 5.45 / 5.38 / 4.79 | 30.0 |

The scene is now at the 30 FPS cap (33.3 ms a tick): the GE wait is mostly the vblank. The repair cannot be switched back
off in a running game (the spheres are rewritten); the off arms are measured before it is poked on.

Thread profiler (b705, same boot, per profiled frame):

| | cycles | pipeline stall | memory stall | i-cache misses | d-cache misses |
|---|---|---|---|---|---|
| off | 27.67 M | 3.41 M | 13.66 M | 67.5 k | 73.5 k |
| on | 10.35 M | 0.59 M | 6.47 M | 24.4 k | 32.9 k |

GE side (dumps `ge_0076` b632 and `ev164_b704_on`): 1041 -> 962 draws, 112.5 k -> 126.5 k vertices (the chairs now
whole from their lists instead of cut by the guard boxes), float-position vertices 25,950 -> 363, list words
27,636 -> 26,627, fragments 1.61 M -> 1.58 M. Static list memory 423 -> 495 KB.

Picture: screenshots of the same dialogue line, b628 and b703: no difference outside the animation.

Other scenes, b700 (baseline) against b705 (repair on), one boot each, FAST=1 SAMPLES=2 (`scenes3.sh`):

| | b700 | b705 |
|---|---|---|
| Heaven (field 28) | 33.89 ms, CPU 30.53 | 34.05 ms, CPU 31.04 |
| Junes West Entrance (field 9 4) | 36.65, CPU 35.72 | 36.41, CPU 35.73 |
| Tank battle (578), hwperf of the log | 35.5 ms a tick (4547 ms / 128) | 35.9 (4591 / 128) |

No repair fires there (no absurd sphere), so these are the same within the noise of one boot each (the tank arm's
probe lost its readback on b705; its numbers are the game's own `hwperf` lines, 8 windows each).

## b707: the ratio rule (`p4_sphere_repair` 2, built, not measured)

With the cause known, mode 2 checks every one-target unskinned geometry once per radius (a 1024-slot table keyed by
geometry and radius bits) and gives a radius above 2 x 2 x its farthest vertex (two doublings or more) the radius one
copy has: 2 x the farthest vertex. The atomic copy is marked dirty whenever it is larger than its geometry's
(b704's test was "absurd" only), and world_direct refreshes an entry whose learned sphere is larger than its
geometry's. The PSPLink session hung before b707 reached the PSP (after a `reset`: echoes came back, device commands
did nothing); the default stays 1 until mode 2 is measured in the event, Heaven, Junes and the tank battle, with
screenshots (mode 2 also changes the culling of props placed 3-20 times, which mode 1 leaves alone).

## Off the screen: `p4_sphere_cull` (b706, off)

The b704 dump draws 317 of its 812 3D draws (33.4 k of 119 k triangles) wholly off the screen, 14 of them chairs: the
event's caller hands atomics to the render callback without RenderWare's visibility test (the PS2's VU code clips their
triangles). b706 adds a per-atomic test of the (true) sphere against the screen planes (`guard_sphere_offscreen`,
unskinned one-target atomics, not sheared shadows or parallel cameras). Off until measured; not measured yet (the
event is at the 30 FPS cap with the repair, so the GE gain shows only in GE time or in a heavier scene).

## b708-b709 (after the PSPLink restart)

- b708 (b707's code, default 1) crashed in the event (`CRASH exception 7 ... wd_direct_draw`, world_direct.h:415,
  badvaddr 0x3f91336c) right after the repair fired: b707's refresh read `w->g` for every entry kind, and only WD_CALL /
  WD_PACK entries set it. b709 limits the refresh to those. Commit 27d190d has the bug; the fix follows it.
- b708 off arm (repair 0, before it was poked on): 72.37 ms, CPU 72.22.
- b709, repair on from boot (mode 1): **33.95 ms, CPU 27.99, GE wait 5.88**. Mode 2 poked on top: 33.75 / 33.62 ms
  (CPU 27.77 / 27.69): no further repair in the event (the chairs at 57 are within one doubling of 2 x 57.5).
- Not measured: `p4_sphere_cull` arms and mode 2 in Heaven / Junes / the tank battle. The arms lost their control
  readback, then the USB link dropped and kept reconnecting (177 "waiting for device" in ~30 min of one usbhostfs run,
  8 in the first minute of the next), and pspsh exited at start: a cable / connector problem, as on 2026-11-06.

## b709-b710: mode 2 and the off-screen cull measured; mode 2 the default

After the cable was reseated (PSPLink and the host tools restarted). b709, one boot per row group:

Event (repair 1 from boot), `p4_sphere_cull` 0 / 1 / 1 / 0: 33.62 / 33.81 / 33.87 / 33.95 ms (at the 30 FPS cap either
way; about 4 atomics a frame skipped). Its GE dump with the cull on (`ev164_b709_cull`): 812 -> 729 3D draws,
119 k -> 107 k triangles, wholly off-screen triangles 33.4 k -> 21.3 k (the 14 off-screen chair draws gone; the rest
comes from paths that do not pass the atomic callback).

`scenes4.sh 709` (mode 1, then 2, then 2 + cull, then 2; mode 2's repairs persist, so mode 1 first):

| | mode 1 | mode 2 | mode 2 + cull | mode 2 |
|---|---|---|---|---|
| Heaven | 34.15 ms | 33.62 | 33.75 | 33.62 |
| Junes West Entrance | 36.67 | 37.90 | 36.98 | 37.48 |
| Tank battle | 35.62 | 36.00 | 35.59 | 35.56 |

Repairs: none in Heaven or Junes West Entrance (so their spread is the noise of one boot); the tank battle has one
geometry mode 1 repairs (1152 vertices, radius 2.6e6 -> 5101) and two more for mode 2 (115,441 -> 14,430 and
70,481 -> 2,202). Screenshots mode 1 against mode 2 + cull (`b709/*4_m1.png`, `*4_m2c.png`): Heaven and Junes the same
(~550-600 pixels apart, the grain); the tank battle differs only in the animated hero and sword.

Decision: `p4_sphere_repair` 2 by default from b710 (b710, mode 2 from boot, event: 33.67 ms, CPU 27.7; the chair now
gets 115 = one copy's 2 x 57.5). `p4_sphere_cull` stays 0: no frame gain measured anywhere; it trims GE work in the
event only. A GE-bound scene with untested atomics is where to try it again. The GE's own time is still unmeasured.

## b711: root cause at the source, false positives, lifetime, GE time

### Why the game doubles

`mdlSetupPreparedModel` (FUN_00477ca0, mdlManager.c) runs `RpClumpForAllAtomics(clump, mdlDoubleAtomicEntryW)` once
for every model object it finishes. `mdlDoubleAtomicEntryW` (FUN_00477900) multiplies each morph target's radius by 2
and sets interpolator flag 2, so the atomic takes its sphere again. The decomp has no other caller and nothing that
halves the radius. The geometry is shared by every copy of a model (the clump is cloned), so N copies leave
2^N x the disc radius.

The intent is evidently one doubling a model: a 2x margin for culling. Skinned models pose beyond their bind-pose
sphere, and the PS2 tests the sphere against the frustum and clips in VU code. The compounding is a side effect of the
shared geometry, not a design. On the PS2 it was harmless: an absurd sphere only meant "always draw, let the VU clip".

### The source-level fix: `p4_sphere_double` (b711, off)

The port now defines `mdlDoubleAtomicEntryW` itself (psp_link weakens the game's symbol). A 2048-slot heap table
(24 KB) keeps, per geometry, the radius bits left by the last doubling and the count of doublings since the radius was
last set by anyone else.

- `0`: as the game: every atomic doubles. The table still counts, for the diagnostics below.
- `1`: an unskinned one-target geometry is doubled once. A later copy that finds the very radius we left keeps it.
  A geometry freed and another one made at the same address has different bits, so it is doubled normally. An evicted
  slot (8 probes full) falls back to the game's behaviour. Without heap memory: the game's behaviour.
- `2`: as 1 for every geometry, skinned and multi-target included.

It acts once at model setup instead of at every draw, so it needs neither b704's atomic marking nor b705/b709's world
direct refresh: atomics and learned entries see the final radius from the start.

### False positives of the ratio rule (mode 2)

Mode 2 asks "is the radius above 2.02 x 2 x the farthest vertex?". It does not ask "was this geometry doubled more
than once?". Every repair now logs which it was (`game xN`, `not since set`, `not a model`), and the window line counts
`game-doubled` against `other`.

- PPSSPP b711 (Heaven, field 63, Junes, event 164): besides the chair (`game x27`) and the prop (`game x25`), mode 2
  repairs a 3-vertex geometry the game doubled **once** (`game x1`). Its disc radius is 0.915 against vertices within
  0.058 of the centre, so 1.83 after the game's single doubling becomes 0.116. It is drawn in the event.
- Disc census (`psp_sphere_census.py --ratio 2.02`): **801 of 28,033** one-target geometries have a disc radius at or
  above 2.02x their farthest vertex. The earlier census (`--ratio 64`) listed 137, none >= 1e6. All 801 unskinned ones
  are shrunk by mode 2 when drawn, even with a single copy.
- Every repaired sphere still contains all of its vertices (2 x farthest + 0.1%). Frustum culling, the guard band,
  RW's world-sector ties and collision pre-tests stay correct **as long as the vertices do not move afterwards**. The
  table re-checks a geometry when its radius bits change. Geometry that the game rewrites without touching its
  radius would be the risk: the effect geometries (rings, wind, after-images) create their own geometry and do not go
  through `mdlDoubleAtomicEntryW`. `eff_after.c` writes radius 1e9 on every update, so it is re-checked every update and
  sized to its current vertices. None of them was seen repaired in the runs.
- Non-culling readers of the radius: `FldShadow_AccumulateAtomicBounds` sums the atomics' world radii into
  `FldShadowCaster.radius` at model prepare time (before any draw, so before any repair). Nothing in the decomp reads
  that field back. Transparent sorting uses the centre, which neither fix changes.

### Lifetime and invalidation review

- Repair table (`sphere_seen`, 1024 slots): keyed by pointer and radius bits. A stale entry can only skip a check
  (a missed repair, a performance effect), never write.
- Double table (`sphere_dbl`): the same. A stale pointer with matching bits would leave a new geometry at 1x its disc
  radius, which still contains its vertices.
- world_direct refresh (b709): the field pass's staleness test compares `w->g` only for `WD_CALL`. A `WD_PACK` entry
  could keep a freed geometry pointer, and b709's refresh dereferenced it. b711 refreshes only while the atomic still
  holds `w->g`.
- Atomic copies (+0x1c/+0x28): b704 marks an atomic dirty when its copy is larger than its geometry's. With
  `p4_sphere_double 1` the game's own flag-2 resync carries the right radius at setup.

### Stress (PPSSPP, poisoned frees)

`pp_warps.py`, kept in the session folder: route into the save, `p4_poison_check 1`, then rounds of field 63
(181 models), Junes, event 164 and Heaven's field, 35 s each.

| Run | Switches | Rounds | Result |
|---|---|---|---|
| S1 | defaults, `p4_ge_prof 2` | 3 (12 scene loads) | no crash, no poisoned read; the same 4 repairs per event visit |
| S2 | `p4_sphere_double 1` (repair 2) | 3 | no crash; the event's setups keep 50 of 79 radii (chair, prop copies); only the `game x1` 3-vertex geometry is still repaired |
| S3 | `p4_sphere_double 1`, `p4_sphere_repair 0` | 3 | no crash |

### PSP (333 MHz, profiling build, eDRAM extras off, FAST=1 SAMPLES=2 arms; ms a frame, CPU in brackets)

Event 164, one boot per row (`s711.sh`):

| Boot | Switches | Frame (CPU) | GE busy (`p4_ge_prof 1`) |
|---|---|---|---|
| A | defaults (repair 2) | 33.62 / 33.95 (28.14 / 28.42) | 24.79 / 24.80 ms |
| B | `p4_sphere_double 1`, repair 0 | 33.62 / 33.76 (27.95 / 28.00) | 24.76 |
| C | `p4_sphere_double 1`, repair 2 | 33.62 (28.13) | 24.77 |

b710 measured 33.67 (27.68) the same way. The source fix alone gives the same frame and GE time as the repair. The
repairs logged in A match PPSSPP's: chair `game x27`, prop `game x25`, and two copies of the 3-vertex `game x1`.

Heaven's field (entered by a `field 28 2 0` request, so not the save's spot that earlier tables used), Junes West
Entrance, tank battle 578 (`s711s.sh`, boots D and E):

| Scene | D: defaults | E: `p4_sphere_double 1` + `p4_sphere_repair 1` |
|---|---|---|
| Heaven field | 40.54 / 41.21 (37.90 / 38.30) | 41.50 / 41.45 (38.72 / 38.72) |
| Junes West Entrance | 38.53 / 38.76 (37.10 / 37.32) | 39.16 / 38.52 (37.61 / 37.07) |
| Tank battle | 36.07 / 36.21 (35.52 / 35.67) | 35.94 / 35.93 (35.63 / 35.59) |

Tank battle repairs in D: 1152 vertices `game x9` (2.6e6 -> 10,203), 132 vertices `game x6` (70,481 -> 2,202), and one
more (3 geometries). None is "other". In E the battle's setups keep 16 of 97 radii.

Screenshots D against E (`host0/b711/*_D.png`, `*_E.png`): Heaven 416 and Junes 384 pixels apart (the
grain), the tank battle 4,005, all on the animated hero, party, turret and its shadow. The arena is the same.

### Memory pressure on the PSP: a layout-sensitive crash (b711-b715)

`stressd.sh 711 2` passed: two rounds of field 63 (181 models), Junes and a battle trip with escape, freed blocks
poisoned, no poisoned read. The pressure step afterwards, `pressure.sh` (Junes, then field 63 and Junes loaded again
while every arena block over 9 KB is refused through `p4_probe_bind_pose 6`), crashed b711 entering field 63:

    CRASH exception 6 at 0f000000 (p4+67fc000) ra 08b12064 badvaddr 3d91336c thread user_main

`ra` is in `mainDrawFrameUpdate` right after `func_003e8110` (RwCameraEndUpdate: `jr camera+0x1c`). The **main**
camera's `endUpdate` held 0x0f000000, so that object had been overwritten. Bisect, same script each time:

| Build | What differs | Result |
|---|---|---|
| b710 | baseline | passed, twice |
| b711 | table kept in mode 0 (24 KB arena block, written at every model setup) | **crashed, 3 of 3** (2 with `p4_sphere_double 1`, 1 with defaults) |
| b712 | b711 without the table in mode 0 | passed |
| b713 | b712 plus an unused 24 KB arena block taken at the same moment | passed |
| b714 | b711's table use, plus a watch: `p4a_free` of the table noted, the table scanned for entries it cannot hold | passed; the table was never freed and never written by another |

b714 does in mode 0 exactly what b711 did and did not crash, and its watch saw nothing. So the fault is not in the
table's reads and writes: it depends on the build's code or data layout. The candidate is a latent corruption on a
refused-allocation path that b711's layout happens to expose. It is not found. The crash catcher's
`p4crash.txt` of that run was not on the memory stick (the one there is from 27 November).

b715 (this branch's final code) keeps the table only when `p4_sphere_double` is on (b712's behaviour). In mode 0
the repair's log says `untracked` (and the window line counts those repairs as "other"). The table check runs once
a window, with the 64 MB range.

| b715 | Result |
|---|---|
| `pressure.sh`, defaults | passed (71,917 refusals, pressure flush once, 1,722 freed blocks poisoned) |
| `pressure.sh`, `p4_sphere_double 1` + `p4_sphere_repair 1` | passed; the table watch silent |
| event 164, defaults | 33.62 / 33.74 ms (CPU 28.36 / 28.55); `p4_ge_prof 1`: 34.00, GE busy 24.84 ms |

Open: the fault b711 exposed is still in the code. It reproduces only with b711's binary (`build/psplink_b711`, kept),
which is the way to chase it: `pressure.sh 711` crashes in about 5 minutes.

### Decision

`p4_sphere_repair 2` stays the default and `p4_sphere_double` stays 0 on this branch. They measure the same
everywhere tested; the repair is the one validated over b703-b710.

The recommendation for after the merge is `p4_sphere_double 1` + `p4_sphere_repair 1`, once the visual check has been
repeated on the lighting branch:
- it changes only what the bug changed, at the moment it happens;
- it leaves the 801 single-copy loose spheres as the game made them;
- mode 1 stays as the absurd-only backstop. It is what b703-b709 ran, and it also covers `eff_after.c`'s 1e9 trail.

The default was not switched here because the visual check of boot E covers three scenes only.

## What was not done, and why

- **Static pack entries for alpha-tested materials** (the task's first plan): not needed for this scene. With true
  spheres the chairs record and replay static lists, which hold the body's own words, both alpha-test passes and
  depth-write states included; the plain pack's alpha refusal (`sp_why 15`) stays. Still a candidate where a pack
  entry would save list memory (495 KB of static lists in the event).
- **The GE's own time**: `p4_exp_ge_time` returned zeros here (it times only `atomic_draw`, and needs `p4_pipeline` 0;
  static list hits never reach it). The GE dump's workload (draws, vertices, fragments) is the measure used so far.
- Remaining slow path in the event, ~1.6 ms a frame: two large background meshes (1692 and 213 vertices) that do cross
  the guard band (`sp_why 16`).

## Tools and switches

- `p4_sphere_repair` (0 / 1 / 2), `p4_sphere_cull` (0 / 1); `p4_guard_trace_nv` + `guard_trace_left` (diagnostic).
- Log: `sphere repair N cull N: geometries .. atomics marked .. atomics off the screen ..` every 128 frames;
  `sphere repair N: geometry ... -> R` for the first 16 repairs; `world direct sphere refresh: N`.
- `tools/psp_sphere_census.py`: the disc's spheres against their vertices (output in build/, game data).
- Session scripts (the session folder): `ev164.sh N [t|o]` (PRE="sym=v" poked before the event), `scenes3.sh N TAG`,
  `hwprof_window.sh N SECONDS`, `abw.sh` (ab.sh run from this worktree's tools).

### Same-path comparison and the PGO profile (b715-b718)

Heaven's field (by request), Junes West Entrance and tank battle 578, one boot per build, back to back (`s711c.sh`):

| Build | Heaven field | Junes West Entrance | Tank battle |
|---|---|---|---|
| b710 (session 1) | 39.99 / 39.79 (CPU 37.64 / 37.57) | 37.29 / 37.45 (36.33 / 36.35) | 35.23 / 35.11 (34.78 / 34.66) |
| b715 | 41.23 / 41.17 (38.41 / 38.19) | 39.20 / 39.10 (37.78 / 37.58) | 36.17 / 36.23 (35.88 / 35.93) |
| b710 (session 2) | 39.73 / 38.76 (37.47 / 36.78) | 37.41 / 37.27 (36.53 / 36.48) | 34.98 / 34.77 (34.60 / 34.38) |
| **b718** (b715 + a fresh profile) | **37.30** / 49.47* (35.72) | **36.46 / 36.17** (35.19 / 34.86) | **33.78 / 33.84** (32.52 / 32.53) |

b711-b715 were 1-1.8 ms slower than b710, and the cause was the profile, not the code. The b711 hook in
`prof_begin`/`prof_end` changes the control flow of every hot function that inlines them: those builds printed
"728 functions without counters ... hot code 66 KB in 144 functions" (docs/pgo.md: the same effect cost the release
68 functions). b716 is a training build of b715's source (`train.sh 716`: Heaven, Junes, tank battle). b718 uses its
profile: "0 without counters, 1 dropped, hot code 186 KB in 320 functions". It is 1.0-2.4 ms faster than b710, whose
own profile was the older b631 one. Plain (non-PGO) builds no longer link: `.bss` overlaps the game image, for b710's
source too.

\* b718's second Heaven arm had two slow windows (42 and 49 ms a frame) with 400 KB more arena in use. It looks like
the first boot's skin-cache writes to the memory stick (b522), but that is not confirmed.

b632 could not be measured on this path: the share's `psplink_b632` PRX is not the one deployed to host0, so the
probe refuses it. b700 (b632's source with PGO) measured Heaven 33.89, Junes 36.65 and the tank battle 35.5 in the
save's own spot (table above in this file).

b718 passed `pressure.sh` (68,776 refusals, pressure flush once, 1,575 freed blocks poisoned, no crash).

**Rule for the merge:** retrain the profile (`P4_PGO=gen`, `train.sh N`, `pgo_summary.py`) after any change to rwsky.c
or the headers it includes, and check that the use build prints few functions without counters.

## Integration with the lighting branch (prepared, not merged)

Trial merge (`git merge-tree perf-alpha-pack perf-b429-b447`, lighting at b636 dbcd868): every port source merges by
itself (rwsky.c, mesh.h included). Three textual conflicts, all mechanical:

- `CHANGELOG.md`: both branches add an entry at the top; keep both.
- `docs/runtime_controls.md`: generated; run `python tools/p4_controls.py --md docs/runtime_controls.md` after the merge.
- `port/main.c`: `#define BUILD`; take the next free number.

After the merge: **retrain the PGO profile** (the lighting changes touch rwsky.c, and a stale profile costs 1-2 ms, above), then build with `P4_PGO=use`. Then run the event 164 arm
(the repair), `pressure.sh` (the layout-sensitive fault above), and `p4_ge_prof 1` in a lit scene to see what
the lighting costs the GE.
