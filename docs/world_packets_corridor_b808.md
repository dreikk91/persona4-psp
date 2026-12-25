# Moving camera in the school corridor, and world packets for fields (b808, 2026-12-08)

PSP, 333 MHz, b808 debug build (hwdbg) unless marked. Corridor = field 6 room 2 (5/19 save). Route
`tools/routes/corridor_lr.txt` (left/right 2.5 s each, 90 s). Script `session/s809.sh N TAG`
(stand / move / stand2 windows, `p4_ge_prof 1`), release: `s809rel.sh N`. Logs `build/psplink_b808/experiments/{h,t,w,s}808_*.log`.

## Where the moving-camera CPU goes (profiled, `profmode t`)

| section (k cycles a frame) | standing | moving |
|---|---:|---:|
| frame | 8,971 | 15,830 |
| world pass (`wpass`) | 1,042 | 5,308 |
| RenderWare mesh path (`mesh` + `mhit` + `mgdraw` + guard `gclass/gloop/gsub`) | 0 | ~7,800 incl. nested |
| model advance (`qmodel`, `aadv`) | 2,239 | 2,784 |
| collision (`cwall`, `catom`) | 244 | 1,094 |

Standing, the static guard lists are reused (`static guard lists ... hits 269`). Moving, ~25 static atomics a frame
cross the guard band. Their packets are local entries, and a local entry that crosses the guard is refused
(`sp_why 16`). Some atomics have no packet at all (`sp_why 4`). These go through RenderWare's body with CPU guard
clipping: `world direct body us: not kept none` 3.5 s per 256 frames, about 13.7 ms a profiled frame. Largest
offenders: 5018 vertices / 13 meshes 2.6 ms, 880 vertices 1.5 ms a frame.

## Corridor-only world packets (the experiment)

The shipped pack builds world packets (runs of 8 with boxes, cut per run) only for battle arenas (`BATTLE_WORLD`).
Test pack: `psp_static_pack.py --path FIELD/PACK/F006 --world-path FIELD/PACK/F006` (19.3 MB, 17 groups), renamed in
place of the ship pack for one boot. Both arms used the same boot: resume, warp `field 6 2`, same spawn.

| arm | CPU stand | CPU move | GE busy | overlay FPS moving | RW body (move) | arena used / refused |
|---|---:|---:|---:|---|---:|---|
| ship pack | 24.7 ms | **40.0 ms** | 23-24 ms | 24.6-26.0 | 11.0 ms a frame | 3,983 KB / 0 |
| F006 world packets | 27.0 ms | **31.4 ms** | 23-24 ms | 28.0-30.0 | 0.8 ms a frame | 4,230 KB / 0 |

- Moving: **-8.6 ms CPU (-21%)**, FPS from ~25 to 28-30. The RenderWare fallback is gone from this corridor.
- Standing: +2.3 ms CPU, hidden here because the frame is GE-bound at 30 FPS (GE wait 7 ms in both). The same
  inside-the-guard cost as Junes (b770: +3.7..4 ms CPU); `p4_world_inside_list` 1 fixes it but costs arena memory.
- Memory in the corridor: static pack groups 743 -> 1,474 KB (arena), mesh cache 377 -> 6 KB (heap: the RW guard path's
  cache), heap free 4.31 -> 4.06 MB. Net about +0.36 MB.

Release b808 (release PGO profile, Heaven save -> warp to the corridor, overlay FPS): standing 30.0, moving 26.5-29.5
(mean 28.7) with the ship pack.

## Why the all-field pack ran out of memory

From the b770-b774 device sessions ([flat_render_device.md](flat_render_device.md)) and the F006 packs:

- Run 1 (all-field pack, no lifetime switch) hung at the second field 6 load: groups were never freed, the mesh cache
  emergency freed nothing and a disc read failed. With `p4_group_scene 30` + `p4_static_group_trim 1536` (defaults
  since b773) the same route had 6 arena refusals (field 6 and the field 20 after it), against 0 for the ship pack.
- World entries are bigger, mostly because they cover more: F006 world 17.0 MB / 422,920 triangles against local
  10.0 MB / 313,795. The local builder refuses 816 geometries (translucent prelight 488, UV rebasing 150, quantization
  148, grid 28). Those draw through RenderWare's body today. Per triangle the world form is 40 B against 32 B
  (de-indexed runs, +52% vertices, 280 KB of prepared GE words).
- Field 6's largest group grows 1.05 -> 1.92 MB, and a group must fit in one free arena block (largest free about 2.2 MB here).

## Copies of static geometry today

1. RenderWare's arrays in the game heap: positions, triangles, UVs, prelight, normals, mesh index lists (840-1,222 KB
   a scene, memory audit b585). Collision and picking read positions and triangles. Only the renderer reads the rest.
2. The pack group in the arena (the GE draws from it).
3. Lists recorded at run time: static lists (up to 1.2 MB at Junes, `sl_try`), inside lists
   (`p4_world_inside_list` 1: +3.7 MB at field 63), world-still lists (small: 2.5 KB held in the corridor).
4. The mesh cache (heap) for atomics still on the RenderWare path (377 KB in the corridor with the ship pack, 6 KB with
   world packets).

## Proposed path (whole game, not corridor packs)

1. **World packets for all fields, pack-side diet first.** The world entry should keep indexed vertices where a run
   allows it, and leave out GE words that the runtime can make from a template. Target: per-triangle bytes at or below
   local entries. Then the all-field pack costs only its extra coverage.
2. **Packets as the primary representation.** After a group is resident and a geometry is drawn only from its packet,
   free (or never keep) RenderWare's UV / prelight / normal / mesh index arrays, about 40-50% of item 1. Keep positions and
   triangles for collision. A geometry that is locked later (UV scroll, vertex animation) keeps all its arrays:
   the pack already refuses locked geometry (`sp_why 1`).
3. **No second copy for inside-the-guard draws.** A packet wholly inside the guard draws from its own prepared GE words
   (one CALL), not from a list recorded from the body. This recovers the +2.3 ms standing cost without
   `p4_world_inside_list` 1's arena use.
4. **Already in place:** per-file groups load when the game opens the file and are released on scene change
   (`p4_group_scene`, trim). Releases go through `ge_free_later`, so nothing is freed while the GE may still read it
   (b773; run 6: 0 late writes in 65 checked blocks). World runs are FlatOut-style persistent chunks: a box per run of
   8 triangles and position-independent prepared GE words, so only crossing runs are cut.
5. **Pass criteria** stay those of flat_render_device.md: no scene slower than the ship pack, no arena or group refusals on the long
   route (s772q), f023 does not fill the arena, no late writes.

## All-field pack, long route on b808 (s810, 2026-12-09)

`session/s810g.sh` (s772g's 15-step route: fields 20, 9/4 Junes, tank battle 578, 6/1, 63/1, 28/2;
`p4_hitch_ms 50`), b808 defaults (`p4_group_scene 30`, `p4_static_group_trim 1536`), `build/flat_allfields3` pack,
log `g810_a808.log`. No crash, 0 late writes, 0 group refusals, 2 pressure flushes, **6 arena refusals** (field 6/1:
4, the next field 20: 2), smallest largest-free block 792 KB (field 6). Same as b772 run 3. The ship pack had 0
refusals and 1,060 KB (b772 run 7). GE drain before releases is gone (worst 123 us). Reloads 48, 7.2 MB, worst 689 ms
inside the load.

Per-scene CPU from that log is not an A/B: hitch logging was on, and the ship reference (b772 r7) is another build and save date.
In it, f20 43-46 ms (r7 49-53), f28/2 42.6 (57.4), but Junes 59-62 (51-57) and f6/1 67-71 (54-56). A clean standing A/B
per field (`s810ab.sh`, no hitch logging) was cut short: PSPLink did not reconnect after the reset that followed the
long route.

## Standing A/B per field, all-field vs ship pack (s810ab, 2026-12-09)

One boot per pack, same save (3/20), same warps, `p4_ge_prof 1`, no hitch logging, 3 windows each. CPU / frame ms:

| field | ship | all-field | CPU delta |
|---|---|---|---:|
| 6/1 | 31.7 / 50.4 | 33.2 / 50.5 | +1.5 |
| 9/4 Junes | 30.7 / **34.6** | 37.7 / **50.5** | +7.0 |
| 20/1 | 36.8 / 50.7 | 39.2 / 50.9 | +2.4 |
| 28/2 Heaven | 31.5 / **34.9** | 34.1 / **50.6** | +2.6 |
| 6/2 corridor | 25.6 / 34.3 | 28.3 / 34.5 | +2.7 |

No arena or static list refusals in any arm (largest free 1.4-3.6 MB). Standing, every field pays more CPU with world
packets, and Junes and Heaven drop from 30 to 20 FPS. The moving gain (corridor -8.6 ms) is real, but **the all-field
pack cannot ship until inside-the-guard packets cost what a static list costs**. Likely cause, to confirm with a profile:
a world packet stays a `WD_PACK` entry in world_direct.h, so every frame runs `static_pack_try` (box classify,
state, material and light keys) instead of the learned one-CALL replay a local static list gets (b770 profile: world
direct 2x cycles, 4x instruction misses with packets). Next: profiled Junes ship vs all, then a cached verdict per
packet keyed by the camera, which replays the recorded CALL while the packet stays inside.

ms0 now: `p4static.bin` = ship pack, `p4static_all.bin` = all-field pack (156 MB, kept for the next A/B).

## Where the standing cost goes, and the fast replay (s811, b808/b811, 2026-12-09)

**Profile** (b808, `profmode t`, standing, cycles per frame at 333 MHz, 2-3 windows each):

| section | Junes ship | Junes all | Heaven ship | Heaven all |
|---|---:|---:|---:|---:|
| frame | 11.02 M | 13.47 M | 12.10 M | 13.02 M |
| world pass (`wpass`) | 3.31 M | 4.54 M | 2.93 M | 3.05 M |
| world direct (`wdir`) | 1.24 M | 2.98 M | 1.05 M | 1.96 M |
| of it `wemit` | 0.69 M | 1.60 M | 0.43 M | 0.92 M |
| per-entry checks (`wltm`+`wkey`+`wvis`) | 0.65 M | 0.64 M | 0.56 M | 0.52 M |
| `wflush` | 0.94 M | 0.59 M | 0.55 M | 0.42 M |
| animation (`aadv`) | 1.52 M | 1.67 M | 2.99 M | 3.06 M |
| models (`qmodel`) | 1.61 M | 1.77 M | 3.17 M | 3.26 M |

None of the Junes packets is inside the guard band. All 38 a frame are crossing packets (`world keep` replays 9728
per 256 frames, `world still` hits 9728, runs computed 0, CPU clip 0). `p4_world_prof`: ~90 us of `static_pack_try`
per packet (cache 11, classify 22, still key 7, keys + replay 50). The rest of the +1.7 M in `wdir` is `wd_flush`
moving inside it (a `WD_PACK` flushes the deferred queue).

**Upper bound for BVH / PVS** (the FlatOut idea): the whole world pass is 3.3 M of 11.0 M at Junes (~10 ms) and 2.9 M
of 12.1 M at Heaven (~9 ms). Of that, visiting the entries (matrix, keys, sphere) is ~0.6 M (~2 ms), and that part is
all a hierarchy can remove. The rest is emitting and flushing lists, which a hierarchy does not change. Heaven spends
more on animation and models (6.2 M) than on the world. FlatOut Head On on PSP (`build/flatout`, FUN_001e391c ->
FUN_001fbb80) never reads `track_spvs.gen`. It allocates a 16384-bit visibility mask and fills it with 0xFF, so
everything stays visible. It reads only `track_bvh.gen` (32-byte nodes and leaves, FUN_00219530).

**b811 `p4_world_fast`** (off by default): see CHANGELOG. A/B on the all-field pack in one boot. CPU / frame / GE busy
ms (fast 1, 0, 1):

| place | fast 1 | fast 0 | fast 1 again |
|---|---|---|---|
| Junes 9/4 | 37.1 / 50.6 / 35.1 | 38.8 / 50.6 / 35.1 | 37.3 / 50.6 / 35.0 |
| Heaven 28/2 | 33.9 / 50.7 / 37.0 | 34.5 / 50.5 / 37.1 | 33.6 / 50.6 / 37.1 |
| corridor moving | 32.1 / 36.9 / 27.3 | 32.5 / 37.0 / 27.3 | |

Fast replays 9472 of 9728 at Junes (0 missed), 6648 of 6912 at Heaven. Arena use unchanged (0 refusals, no new holds).
Moving, it hardly applies (38 fast replays, 44 misses per 256 frames).

**The GE is the limit.** The frame stays at 50 ms because the GE is busy 35-37 ms with the all-field pack (ship:
29.8 ms at Junes). `p4_ge_prof 2` at Junes, the same boot, the "world" kind:

| arm | world packets | `p4_exp_no_world` (RW static lists) | delta |
|---|---:|---:|---:|
| normal | 20.6 ms | 15.7 ms | +4.9 |
| textures off (`p4_probe_fill 8`) | 14.2 | 13.2 | +1.0 |
| constant mip level 1 (`p4_probe_tlevel 1`) | 30.8 | 25.6 | +5.2 |
| point sampling (`p4_probe_tfilter 1`) | 20.2 | 15.4 | +4.8 |

Same atomics, same rasters, and culling is the same class rule for both paths. The extra GE time is in texture fetch.
It is not the LOD choice and not the filter. Geometry counts (ISO): F009_004 has 6,674 triangles, RW strips 1.85
indices a triangle, packets 2.28 vertices a triangle. That vertex difference is too small to explain 5 ms. What
differs in texturing: packets carry s16 UVs with `sceGuTexScale/Offset` and wrap REPEAT, and their triangles come in
runs of 8, one PRIM each. Next step: a GE frame dump of one Junes packet against its static list (state words,
TMS/TOFF, UV ranges), then a pack-side fix (UV range / order) rather than more CPU work. Until the GE side is fixed,
neither Junes nor Heaven can reach 30 FPS with the all-field pack, whatever the CPU does.

## GE dumps: why packets cost more GE time standing, and the fix (s812-s813, 2026-12-09)

GE frame dumps on the PSP at Junes (9 4) and Heaven (28 2), the same boot and camera, `p4_exp_no_world` 0 (packets)
and 1 (RenderWare static lists); `tools/ge_dump_compare.py` plus command, state and texture-cache walks.

| Junes, b811 | packets | RW lists |
|---|---|---|
| PRIMs | 10,666 (avg 20 vertices) | 952 (avg 188) |
| vertices / triangles | 212,682 / 167,796 | 179,494 / 165,548 |
| texture switches / TFLUSH | 120 / 273 | 120 / 275 |
| UVs | s16 + TexScale/Offset, REPEAT | the same |
| texture-cache model misses (128 B blocks, LRU 8 KB) | 95k | 118k |

- Ruled out: UV format, redundant texture state, triangle order/locality (the packets' order is no worse).
- Cause 1 (Junes): one PRIM per 8-triangle run, each run its own strip (+18% vertices); the GE pays per PRIM, much more
  with texturing on (s811: +4.9 ms textured, +1.0 ms untextured).
- Cause 2 (Heaven): alpha-tested fog planes whose pixels all fail the test drew both passes on packets (`ATST GEQUAL
  0xBE` with depth write, then `LESS` without): `draw_vertex_alpha` refused 4444/5650 vertices, so the packets' known
  alpha bounds were never used; RW lists (8888) drew them once, untested, no depth. +815k fragments (3D 2.52M vs 1.70M).

Fixes:

- b812 pack layout ("windows"): a world mesh is one strip (RenderWare's own strip when it still holds the same
  triangles, else the greedy strip); the boxes stay per 8 real triangles, each a window of the strip (starts on an even
  vertex, shares 2 vertices with the next). Mesh list: VTYPE, BASE, VADDR, one PRIM, RET (zero words, RET: the word
  count stays 4 + runs). `static_world.h` `sw_emit_run` joins consecutive drawn windows into one PRIM (and list runs,
  also in old packs). Clipping granularity unchanged (8-triangle boxes, CPU cut per window). Pack 156.4 -> 143.8 MB.
- b813: known alpha bounds used whatever the vertex colour (guard.h `draw_vertex_alpha`).
- Fast replay (b811) checks the state key too.

PSP, 333 MHz, all-field windowed pack, hwdbg build, standing (GE world ms from `p4_ge_prof 2`; frame = hwperf ms/128):

| | Junes packets | Junes RW lists | Heaven packets | Heaven RW lists |
|---|---|---|---|---|
| b811 GE world | 20.6 | 15.7 | - | - |
| b812 GE world | 16.2 | 15.8 | 20.8 | 16.8 |
| b813 GE world | **15.1** | 15.7 | **15.8** | 16.9 |
| b813 frame / CPU | 35.0 / 34.2-34.7 | 34.4 / 32.4 | 34.8 / 33.0-33.1 | 35.1 / 32.6-33.2 |
| b813 PRIMs in the dump | 1,026 | 952 | 3,184 | 3,539 |

Screenshots of the dumps match the RW lists (differences: idle characters, particles). Not yet re-measured on b813:
the corridor moving gain and the long-route arena refusals (the pack is 12.6 MB smaller). Junes CPU is still +1.8 ms
on packets against RW lists.

ms0 now: `p4static.bin` = b812 windowed all-field pack, `p4static_all.bin` = old all-field, `p4static_ship.bin` = ship.

### Per field and corridor on b813 (s814, 2026-12-09)

Running b813 with the windowed all-field pack (one boot, no pack copy), the s810ab windows (`p4_world_fast` 0, the
default) against the s810ab numbers of b808 (ship and old all-field packs, other build):

| field | b808 ship frame / CPU | b808 old all-field | b813 windowed all-field |
|---|---|---|---|
| 6 1 | 50.44 / 31.66 | 50.50 / 33.21 | 50.57 / 32.72 |
| 9 4 Junes | 34.62 / 30.67 | 50.50 / 37.72 | **34.47 / 32.55** |
| 20 1 | 50.70 / 36.79 | 50.90 / 39.18 | 50.70 / 37.58 |
| 28 2 Heaven | 34.91 / 31.47 | 50.57 / 34.12 | **34.93 / 32.09** |
| 6 2 standing | 34.29 / 25.62 | 34.47 / 28.32 | 34.29 / 27.34 |
| 6 2 moving (corridor_lr) | 40.0 (b808 doc) | 36.9 (b811 fast 1) | **36.63 / 31.82** |

- Frame time equals the ship pack in every field; the corridor moving gain stays (40.0 -> 36.6 ms).
- CPU still +0.6 (Heaven) to +1.9 ms (Junes) over b808 ship; the frames hide it (GE / vsync bound).
- Arena: 0 refusals in every standing window; 1 refusal in the report covering the corridor walk and the field 6 1
  reload after it (peak 5.4 MB, largest free 1.2 MB), none on the 20 1 and 9 4 reloads that followed. b808's full long
  route had 6. The full 50-minute long route was not re-run.

## b815-b816: fast replay default, chunked groups, RenderWare arrays released (s816, 2026-12-09)

Numbers and switches: CHANGELOG b815-b816. Open points:

- `p4_rw_slim` slims only on a packet's recorded draw (static_pack_try's tail). Geometries that the fast or keep
  replay drew before the switch was set stay full until their field is loaded again. A wrapper that also slims after
  replays was written but not run on the PSP.
- What a slim geometry saves is game heap (80-240 KB a field), not arena. The arena's largest free block at field 6
  is still ~800 KB with the all-field pack (ship ~2.3 MB). Chunked groups make that harmless for group loads (0
  refusals); other large arena requests were not seen to fail.
- Not done: the PPSSPP stress run (`tools/psp_stress.py`, no PPSSPP install on this machine) and a lock or restore
  path seen on hardware (0 restores in s816). The full acceptance route is next.

## b817: rw slim completed, memory measured (s817, 2026-12-09)

Numbers: CHANGELOG b817. The b816 open points are answered as follows:

- Fast replay: slims now (fast-first geometry included). Restores on purpose (`p4_slim_exercise`): lock, body, group
  and lock-flag paths restore exact arrays (key checked). Destruction: 467 geometries destroyed, table consistent.
- Modification: a lock (any mode) restores first, and a locked geometry drops its packet binding. After that the
  binding's key is made again from the geometry's own arrays: an unchanged geometry finds its packet again, a changed
  one finds none and RenderWare draws it. A restored geometry is never slimmed again, so a stale record cannot come back.
- Restore cost is the risk: 5.7 ms average, 110 ms worst, synchronous on the drawing thread. Normal play made none.
  If one shows: read a group's records in one sorted pass, or move restores to the disk thread with the body path
  waiting one frame.
- Normals (83-194 KB a field, all in lit keys) stay. The morph target's normals pointer is the lit signal for the
  pack key, world direct and the body lighting, so releasing them needs a stored lit flag at each of those readers first.
- Memory: the game heap has 14-16 MB in one run in fields (mostly unclaimed); the 8 MB arena's largest free block is
  ~0.5 MB at field 6/20. Do not grow the arena on that alone. The long route's battles and events are unmeasured.
  Next: run the route with memaudit and `p4_group_heap_kb 4096`, and keep it if the heap never runs short.
- Load without the arrays (item 4): the key hashes the arrays, so the stream reader would need the key before it
  reads them: a pack table from (file, offset of the geometry in it) to key, and an override of the geometry stream
  read that skips prelight, texture coordinates and the bin mesh's indices for a known world geometry. Not built: it
  only moves the 80-240 KB a field that slim already frees, and the heap is not short.
- p4static.rst could become a table of disc offsets (records are on the disc verbatim) and save the 20.5 MB on ms0,
  but each restore would then read 32-bit indices from the container. Worth it only together with cheaper restores.

## s819: Heaven bridge run, three packs (PSP, b818, 333 MHz, 2026-12-09)

Recorded route `tools/routes/heaven_bridge_run.txt` played twice per arm: one unmeasured warm-up, then 4 probe windows.
Hitch log off, `p4_ge_prof 1`, rw slim off. All numbers are from the PSP, ms per frame.

| arm | CPU | frame | GE busy | world packets runs / ranges / CPU clip runs / cut tris (per frame) | fast replay hit / miss | arena refused |
|---|---|---|---|---|---|---|
| windowed all-field pack | 41.6 | 42.2 | 25.7 | 716 / 81 / 82 / 12 | 0.6 / 0.8 | 0 |
| same, `p4_exp_no_world 1` | 47.3 | 47.6 | 26.6 | - | - | 0 |
| ship pack (21-11, no world packets) | 46.1 | 46.4 | 26.7 | - | - | 0 |

School (field 6 1, standing): all-field 36.2 CPU / 41.4 frame, no-world 33.5 / 35.1, ship 44.8 / 45.6. GE busy there is
28-29 ms with frames up to 35-39 ms.

- The windowed all-field pack is the fastest arm on the run, 4.5 ms CPU ahead of the ship pack. It is not the cause of the
  15-20 FPS seen while running. The ship pack on ms0 has no world packets, so it behaves like the no-world arm.
- No group loads, no arena refusals and no list records were seen during the run. World still saves 51 entries per
  256 frames and misses about 26 times a frame (expected, since the camera moves).
- Moving cost in the world-packet path (`p4_world_prof`, per frame): runs 2.1 ms (positions 0.56, classify and words 0.33,
  cut 0.58), meshes 0.95, classify 0.48, cache 0.28, about 3.8 ms in all. The cut stage handles 82 crossing runs a frame
  for 12 triangles actually cut.
- RenderWare body: 4 lit geometries (flags 0x77, 1760-2731 vertices, 8-10 meshes, why -1) go through the body every
  frame at about 0.4 ms each, roughly 1.7 ms a frame.
- School standing: the packets miss their fast replay (129 hits vs 697 misses) and still lists (730 vs 6273) even with the
  camera still, and they cost 2.7 ms CPU over no-world. That is the next lead for the school.

## b819-b820: why still lists and fast replay miss (PSP, 333 MHz)

`p4_still_why` (b819, P4_HW_PROFILE) logs why fast replay and the still lists miss, how far the world-still key moved,
and which world-direct entries moved their model matrix.

- Heaven standing: every fast-replay miss is the camera key (936), and every still-list miss is the projection
  matrix, with changes below 1e-3. The camera is still but jitters slightly, so the exact-match keys never hold.
- School standing: fast misses are mostly the camera key (135) plus 6 epoch bumps; still-list misses are larger
  matrix changes. The moving world-direct entries are the same four geometries in both fields (0xab258c0, 0xab238a0,
  0xab25140, 0xadd33c0, character attachments). They are the "4 lit geometries" above, not field geometry.
- Run profile (`p4_clock_prof`, b819): mainDraw 23.9 ms, linkOt 8.7, collision 1.8 + 0.6 on the skipped tick, shadow
  camera 0.5. Inside the draw: key 5 lists 7.1, particles 2.7 (orbit emitter 2.5), key 6 2.1, env pass 0x109 2.0,
  party panel 1.5, calendar 0.85, fonts 0.6.
- School profile: mainDraw 17.4, showraster 6.1 (waiting on the GE), linkOt 4.9, shadow camera 3.0. The school is
  GE-bound, not CPU-bound.

`p4_world_still_tol` (b820, default 0) lets a still list survive a projection change when it moves every vertex of the
pack box by at most that many pixels, and only when the whole box stays in front of the near plane at both keys. It
is unmeasured: in s820 ms0 held a ship-sized `p4static.bin`, so no world packets ran. Measure it with the
windowed pack before making it the default.

`POOL_VERTICES` in rwsky.c dropped 125K -> 124K to fit the image under BSS (s817 peak was 59.9k of a 62k half).

## b821-b822: still tolerance with a screen margin; Heaven run on b821 (PSP, 333 MHz)

s820's projection tolerance was not safe as written: run boxes and code words cull runs against the screen planes
(1.001 w), so a list kept under one view could miss a run that is up to N pixels on screen under the next view.
b821 classifies a list that may be kept (the last view was within N pixels) with the screen planes moved out by
N pixels (`ws_wide`, `sw_sx`/`sw_sy`); the key records the margin and `ws_take` accepts only views within it. The band
decisions keep >= 128 pixels to the GE's 2048-pixel window (N <= 64); off-screen points cannot reach the screen
under that bound. The key is the classification view, not the previous frame, so drift does not accumulate.

Pack: ms0 `p4static.bin` was ship-sized during s820. s821 restored the windowed all-field pack from
`build/allfields_b816/p4static.bin` (143845184 B, sha256 58bca228..., same file as b812's `p4static_w.bin`),
read back from ms0 and compared.

| s822, bridge route, b821 | CPU ms | frame ms |
|---|---:|---:|
| tol 0 | 37.82, 36.55 | 38.55, 37.50 |
| tol 64 | 36.72, 36.65 | 37.71, 37.68 |
| tol 64 + font/calendar skip | 36.80 | 37.76 |

- The tolerance is neutral while running: still hits go from about 200 to about 3100 per 256 frames, and classified
  runs fall from 182k to 50-130k, but CPU time does not move outside noise. It stays off.
- Standing (s821, corrected from the PSPLink SCENE log): the camera had settled in field 44 room 0,
  step 109 before the tolerance test. Both tol 0 and 64 gave 0 still misses, 23.4 ms CPU and 30 FPS.
  Screenshots differ only on animated characters. Earlier in that boot, Heaven field 28 room 2, step 110
  had a stationary stretch around 29.4 ms CPU after manual movement. The two views are different.
- The school A/B in s821 is not valid: field 6 1 after `goto` plays an event (the camera pans with running
  students), and the scene differed between arms.
- The run is 36.6 ms CPU on b821 vs 41.6 on b818 (s819), with tol 0 too. Between those builds came the other agent's
  commits (guard.h winding, `p4_cull_back` 1, world direct guard-list views), not this work.
- Model census on the run (s822, per tick incl. skipped): 5.8 ms over 9 models. Field model 102 (the orbit emitter's
  ~65 particles, docs in memory p4-flat-bones) 2.05 ms, party ids 4/7/1/3 0.75/0.69/0.61/0.40 ms (many pose
  updates unchanged: 154-355 of 512), type 5 id 5001 0.64 ms, field models 21/24 0.35/0.21 ms.

## b822-b826: Heaven CPU items (PSP, 333 MHz, bridge route, all-field pack)

Sessions s823-s826 (2026-12-09, 8 + 7 + 7 + 6 min). Run-to-run spread of the bridge route is about 1-2 ms between
boots, so single-arm differences below that are noise; arms alternate within one boot.

- `p4_pose_lazy` on by default (b823). s823: run CPU 38.95/38.44 (off) vs 38.91/38.64 (on), neutral; it defers
  ~27.4k node writes per 256 frames and only ~540 are written back on read (98% never stored); lost 0; Junes 9 4
  shots with moving NPCs normal. It defers RwFrame writes only: key interpolation, blending and the hierarchy
  multiply still run (`docs/draw_state.md`: redundant pose updates are well under 1 ms).
- `p4_fx_keys` (b823, on): `mdlEffectSampleKeyState` memoised per emitter and particle age (port/fx_keys.h). s824:
  ~62 of ~62 samples a tick copied, key changes 0; CPU 38.10/37.86 (off) vs 38.02/37.19 (on), -0.4 ms average.
- `p4_fx_tilt` (b824, keyed by angle bits since b825, on): the orbit emitter's per-particle tilt matrix (two
  rotations and a combine through emulated VU0) copied from a memo. s825 (keyed by state pointer, 27% kept):
  37.48/37.40 vs 37.26/37.16, -0.2 ms; s826 (keyed by angles): 77% kept, 36.58 ms on one arm.
- Party panel (s825/s826, `p4_clock_prof`, sub-keys in `cmpPartyPanelDrawRow`): `cmpPartyPanelDraw` 1.6 ms a frame;
  its 12 sprites 1.0 ms, 8 gauge quads 0.4 ms, HP/SP reads 0.1 ms. The flush a 2D draw starts with (instance batch,
  late pass; key 0xa00f0000) is 0.16 ms a frame in all, so the sprite cost is the sprite path itself.
  b826 `p4_sprite_stack` (off, not yet measured) puts `sdkSpriteDrawOnceScaled`'s temporary node on the stack
  instead of chkmem's allocate/free.
- Draw keys on the run (s826, ms a frame): key 5 7.4, key 8 2.9, key 6 2.3, env pass 0x109 1.9, key 0xb 1.7
  (58 calls), party panel 1.6.

## b827-b829: pose cache, 2D merges, sub-key profile of the Heaven run (PSP, 333 MHz, bridge route, all-field pack)

Sessions s827-s829 (2026-12-09, 7 + 8 + 8 min). Arms alternate within one boot.

- `p4_pose_cache` (b827, off): bone matrices of a hierarchy update kept by a hash of all inputs (flags, keyframes,
  parent matrix, scale hook). Mode 2 check: 0 diffs. Only ~9% of updates would hit on the run (idle and run
  animations change every tick), and s827 base 35.89/35.87 vs cache 35.99/36.13 ms CPU: neutral. Kept off.
  Undrawn ticks already skip bone matrices (`p4_frameskip_bones`) and keep their anim time step
  (`p4_anim_skip_kadd`); the bone work left is on drawn ticks.
- `p4_prim_merge` + `p4_2d_fb_keep` (b827-b828, on since b829): runs of queued 2D quads in the ordering table drawn
  as one indexed list; the GS alpha-test split keeps the 2D state cache. s828: CPU 36.18/36.09 -> 35.37/35.50 ms;
  OT node 11 1.9 -> 0.7 ms; full 2D state sets 13.2k -> 5.9-9.2k per 256 frames. Base/new shots: HUD the same.
- `p4_ui_native` (b450 switch, first PSP A/B): s829 base 36.20/36.30 vs native 35.51/36.08 ms CPU (-0.45 ms).
  Heaven shot with it: party panel, calendar and text the same. Still off until menus, dialogue and battle are
  checked.
- Clock-profiler sub-keys (b829, profiling builds): world passes 0x500 whole, 0x501 sphere+frustum, 0x502 render
  callback, 0x503 state compare, 0x504 keys, 0x505 fast_ok, 0x506 queued emission, 0x507 fast emit, 0x508 sentinel
  walk, 0x509 list lookup, 0x50a direct decision, 0x50b watched body; skin 0x10a list key, 0x10b bone words,
  0x10c skin_bones, 0x10d skin_geometry; atomic 0x110 fx, 0x111 prepared list, 0x112 ib/memo/fp, 0x113 env list,
  0x114 env test; 2D 0x20f immediate draw, 0x210 sprite/glyph quad; sprite once 0xa0fd0001 node, 0xa0fd0002 draw.
- s829 profile (fine sub-keys inflate it: 47.8 ms profiled vs 36.2): the world passes (OT 5, 6, 8) cost ~2.7 M
  cycles a frame; of that the per-entry direct decision (0x50a) is ~1.5 M, the watched/fade bodies (skinned party,
  0x502) ~0.9 M, queued emission ~0.26 M. Key 8 is almost all direct decisions (~100 entries a frame). Six skinned
  atomics run the body every frame as "not kept: none" (0.4-0.6 ms each, their skinning). Sprite draw-once 0xa0fd0002
  ~0.37 M for 16 sprites (each up to 9 quads with borders).

## b843: crossing packets drawn in phases (`p4_world_batch`, on)

While the camera moved, each crossing world packet flushed world direct's queue and ran `static_pack_try` in place, so
the decision, emission, classification and key code evicted each other once a packet. b843 queues a packet whose kept
words are still valid; `wd_flush` first makes the run lists of every queued packet, then emits everything in the game's
order. It applies only when the camera key differs from the packet's last draw: a still view keeps the b811 replay.
Material colours are rechecked once in 32 frames on this path too, as on the b811 replay.

PSP, 333 MHz, thread profiler off, one boot, all-field pack 58bca228, arms alternated, means of 128-frame windows:

| Scene | off: CPU ms / FPS | on: CPU ms / FPS |
|---|---|---|
| Heaven, `side_lr` route (8 windows an arm) | 40.83 / 23.95, 40.79 / 23.87 | 39.94 / 24.28, 40.05 / 24.11 |
| Heaven, standing (the camera jitters; 10 windows a side) | 34.34 / 27.9 | 33.71 / 29.1 |
| Tank battle 578, menu held (still camera: 0 packets grouped) | 36.69 | 36.69 |

About 13 packets a frame in Heaven, 0 fallbacks to the body. Shots show the same scenery standing, running and in battle.
Not measured: a battle with a moving camera (the only place the ship pack has world packets), other fields, and the
no-room fallback, which never ran. Instruction and data cache misses were not counted, only CPU time.

## All-field pack is the release default (2026-12-20)

`tools/psp_static_pack.py` now builds every field and arena as world packets (`FIELD_WORLD`); `--battle-world-only` is the
old default. The pack had been left at the arenas because of b808 (s810: Junes and Heaven 30 -> 20 FPS standing, 6 arena
refusals on the long route). b812-b813 removed the standing cost and b816's chunked groups the large blocks, but the
default was not changed then. The card space (143.8 MB against 104.7) does not matter (user decision).

Rebuilt with the new default: 143,845,184 bytes, sha256 58bca228..., the file the PSP ran in every session below. 16,327 of
23,854 entries are world packets; 380 arena entries, all still in world form.

b843, PSP, 333 MHz, profiler off, packets against `p4_exp_no_world 1` in the same boot (close to the old release, not the
same file; s819 had the two 1.2 ms apart). CPU / frame ms:

| Scene | without field packets | all-field |
|---|---|---|
| Heaven `side_lr` route | 41.94 / 43.26, 41.91 / 43.01 | 39.67 / 41.22, 39.58 / 40.82 |
| Junes 9 4 standing | 28.52 / 33.46, 28.52 / 33.48 | 29.46 / 33.48, 29.36 / 33.40 |
| School 6 1 standing (one arm with packets) | 27.30 / 33.54, 27.34 / 33.49 | 27.55 / 33.58 |

Standing costs up to 0.9 ms CPU and no frame time. Chain 20 1, 63 1, 6 2, 20 1, 9 4, event 164: 0 arena refusals, 0 group
refusals, no crash; smallest largest-free block 385 KB (field 6 1, just before the chain). The full 50-minute route was
not repeated.

### `p4_ui_native` (b843): stays off

| Scene | off, CPU ms | on, CPU ms |
|---|---|---|
| Tank battle 578, command menu | 36.81, 36.62 | 36.68, 36.70 |
| Heaven route | 39.67, 39.58 | 39.59, 39.49 |
| Event 164 dialogue | 30.41, 30.46 | 30.43, 30.43 |

The -0.45 ms of s829 does not repeat. Pictures look the same in the battle command and skill menus, the main, Skill and
Item menus, and two dialogue lines with a portrait. Correct where checked, no gain.
