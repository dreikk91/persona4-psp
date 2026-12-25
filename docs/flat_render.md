# Experimental renderer redesign: flat, prepared-once world rendering (b760, 2026-12-05)

Branch `experiment/flat-render` (from `perf-direct-render` b751, with `fix/issue38-list-overflow` merged). Question from
the brief: would a simpler, PSP-oriented, data-oriented renderer ("prepare once, render many", small hot path, no
dependence on a still camera) beat the layered RenderWare path with its caches, prepared lists, memo, offline packs and
guard-result caches? Not merged; nothing in the default path changes. PSP numbers are still to be measured
(`tools/psp_flat_ab.sh`); everything below marked PPSSPP is counts only, never timing.

> **Correction (b770 integration, 2026-12-06):** the PPSSPP runs labelled "shipped pack" or "ship" in this document
> and in `docs/flat_render_device.md` before b770 used `build/psp_dist`'s `p4static.bin`. That file is a version-2 pack,
> and the runtime has read only version 3 since b533, so it was rejected (`is not a version 3 pack`). Those runs had
> no pack: the PSP built its own entries at runtime (all three kept logs of such runs show the rejection). The
> "all-field" runs are not affected. The version-3 baseline
> is `build/ship_pack_b770` (`docs/flat_render_device.md`).

## 1. Answer in short

The architecture the brief asks for already exists in this port: **world packets** (P4ST_WORLD v3, b538+,
[static_pack_ge.md](static_pack_ge.md), [offline_static_b451.md](offline_static_b451.md)). An offline tool cuts each
static atomic into runs of 8 triangles with a box. At run time the runs inside the guard band go to the GE as merged PRIM
ranges straight from the pack, crossing runs are cut in place, and no per-camera cache exists, so a moving camera costs
the same as a still one. That is the Xenosaga shape plus the guard-band work Xenosaga never needs (section 2).

What was missing is coverage: `tools/psp_static_pack.py` only built world packets for the battle arenas
(`BATTLE_WORLD`). Field geometry (Heaven, Junes, the school) went through the per-frame guard path and the static-list
caches, which invalidate every frame the camera follows the party ([world_move.md](world_move.md): the view changed in
254 of 256 frames while running). So this branch does **not** add a third renderer. It builds world packets for Heaven
fields 20, 28 and 44 and adds one switch to A/B them in a single boot. A third renderer would duplicate WD_PACK almost
line by line and add another set of paths to keep correct.

## 2. Xenosaga PSP port (a separate Xenosaga port, b47 device log)

`ge_3d.c`: one flat loop over the game's own culled block list. `build_mesh_entry` converts a block once into a
`GeMeshEntry` (GE-format vertices, a `GeSubDraw` per material) cached by block pointer; `draw_one_block` writes raw GE
words (matrix, state through a shadow struct that skips unchanged registers, PRIM) into a double-buffered sub-list;
`xsg_ge_3d_flush` CALLs it once. No CPU clipping: Xenosaga's cameras and scale keep geometry inside the guard band,
and the GE clips near.

Device log `xsg_psp.log` (333/166 MHz):

| scene load | draws | vertices | 3D CPU |
|---|---|---|---|
| light | 218 | 72,452 | ~2.6 ms |
| heavy | 450-550 | 83-89k | 3-7 ms (~10-13 µs a draw) |

The mesh cache grows from 2.8 to 7.6 MB. What transfers to P4: the cost per draw comes from state words and the CALL,
not vertices, and caching by source pointer with no camera in the key never invalidates. What does not transfer: P4's
field cameras put large floor and wall atomics across the guard band every frame, so a renderer that skips the CPU
guard work drops triangles on the PSP. PPSSPP draws them anyway, which is why this cannot be checked in PPSSPP.

## 3. Audit of our path

The path, in order: `atomic_render_body` → `atomic_draw` → `sl_try` (static lists, [static_list.h](../port/static_list.h))
→ `draw_meshes_body` ([mesh.h](../port/mesh.h)) → guard ([guard.h](../port/guard.h)) / skin ([skin.h](../port/skin.h)) /
env ([env_list.h](../port/env_list.h)); the packed path goes `static_pack_try` ([static_pack_runtime.h](../port/static_pack_runtime.h))
→ `world_direct.h` / `static_world.h`.

The guard band is handled by seven overlapping mechanisms: the CPU guard cut (`GUARD = 8 × w`), guard results (b236),
gview lists (b288), `sl_guard_still`, `guard_safe`, `guard_runs` and chunk boxes / `guard_small`. All but world packets
key on the camera.

- **Costly while moving**: guard results, gview lists and refused static lists. Their keys hold the view, so every
  frame of a following camera is a miss: the atomic is drawn through the CPU guard path *and* re-recorded.
  [world_move.md](world_move.md) (PSP, field 28 running) has the numbers: 5120 guard-result misses per 256 frames, all
  "camera changed".
- **Complicated but cheap**: memo, prepared lists, the state cache. They hit regardless of the camera.
- **Already the target shape**: world packets. No camera in any key; the per-frame work is box tests per run
  (VFPU) plus cutting only the crossing runs.

## 4. What this branch changes

| commit | change |
|---|---|
| 5bbbb36 | merge of fix/issue38-list-overflow, BUILD 760 |
| 5ee98f2 | link fix for the merged branch (census tables on the heap, list hunt and `drawn_root` in the VU block); `p4_exp_no_world` |
| this | `tools/psp_flat_ab.sh`, this document, `p4_exp_no_world` in the probe's defaults |

- `p4_exp_no_world` (profiling builds; a constant 0 in release): with 1, `static_pack_try` refuses world entries
  (`sp_why = 4`), so those atomics go back through the static list / guard path. Pokeable any frame.
- The asset pack `build/flat_world/p4static.bin` is built with
  `--world-path F222_ … F247_ --world-path F020_ --world-path F028_ --world-path F044_` (105 s). F020 gets 68 world
  entries (22.5k triangles, including every costly entrance piece: t1456, t1280, t1152, t1106, t960, the t580 spot);
  F028 196; F044 248.
- Memory: the pack on the memory stick grows from 93.7 to 106.4 MB. Entries load per field into the existing static
  pack arena; the arena's peak stays the same or drops (section 9: the guard path's lists go away).

## 5. PPSSPP counts (no timing)

Running sideways (`side_lr`), per 256 frames:

| scene | world packets | guard path | static record time | CPU cuts |
|---|---|---|---|---|
| field 28 | on | 0 calls | ~0 | ~546 run boxes, 78 crossing runs and 14 cut triangles a frame |
| field 28 | off | 762-3468 misses, 305-1352 refused | 64-146 ms | |
| field 20 room 1 | on | 0 / 0 | 0.2-3.5 ms | ~230 crossing runs, ~40 cut triangles a frame |
| field 20 room 1 | off | ~3800 misses | 188-340 ms (worst frame ~100 ms) | |

Pictures: field 28 standing on/off differ only by edge pixels on the gate bars (two s16 quantisations). Field 20
differs only in the animated fog, particles and characters. The four "pack 98" refusals are skinned characters
(flags 0x77), not world geometry. Guard-band drops cannot be seen in PPSSPP: check the device screenshots.

## 6. Earlier and failed experiments (kept, switches untouched)

- b298-b305: camera-keyed guard caches and gview lists: hit only with a still camera ([world_move.md](world_move.md)).
- b451-b454: offline static packs, the first form of world packets ([offline_static_b451.md](offline_static_b451.md)).
- b740-b743: `p4_sl_guard_still`, `p4_guard_safe`, `p4_guard_runs`: smaller misses while moving, still keyed on the view.
- experiment/native-renderer: a separate renderer branch (its docs/native_renderer.md), not merged.

All their switches remain; nothing was deleted.

## 7. Device session (to do)

`sh tools/psp_flat_ab.sh` (setup in its header). It reloads the floor before every arm and runs these:

- scenes: field 28 (floor 110), field 20 room 1 (floor 1), the 9th floor (floor 109)
- world packets on and off, standing and running, lighting off and then on
- on a 2000 (2 MB eDRAM) and a 3000 (4 MB): world packets put more words into the list, and that may matter on 2 MB

The repo has no PSP lock file: run it inside the device session, never in parallel with another agent's PSPLink work.
Also check device screenshots of field 20's entrance for dropped triangles.

Decide after the numbers:

- if world packets win while running and look right: build them for other fields (Junes F009, the school) and
  measure the lit and translucent refusals (`sp_why 11`);
- if they lose: keep the switch and record why here.

The scenes the brief also lists (Junes West Entrance, the food court, the tank battle, encounter 512, a cutscene) use
fields this pack does not cover yet; the battles already have world packets on main.

# Part 2: how far WD_PACK can go toward one data-oriented renderer (b761, 2026-12-06)

Task: audit what still takes RenderWare's body, the memory cost of world packets everywhere, and whether the paths can
consolidate around prepared descriptors, direct GE words and one state shadow, without a third renderer. The other
agent owns the device runs and the display-list and batch-classification work; nothing here touches those.
PPSSPP only: counts, memory and pictures, no timing conclusions (the census's microseconds are emulator time).

## 8. Coverage: what still takes the body (`p4_cov_census`)

`port/cov_census.h` wraps `atomic_render_body` in profiling builds (release: no code). Each atomic the body draws gets
a class (the first that applies: shadow, camera texture, skinned, MatFX env, translucent, lit, moving rigid, still
rigid) and a path (culled, instance batch, memo, far proxy, prepared list, world packet, env list, GE skin, CPU skin,
CPU guard cut, plain, fx_direct). The line `cov census <class> not on a packet, sp_why:` gives the static pack's
reason for the ones not drawn from a packet. Atomics that world_direct.h draws without the body (WD_CALL, WD_PACK)
are not in the census; its `world direct check` line counts them (`direct`).

PPSSPP, one boot from the Heaven save: field 28 standing then running sideways, warp to field 20 room 1 (running),
Junes West Entrance (field 9 room 4, rain), battle 512. Per frame (the census counts per 256 frames, divided):

| scene, pack | direct (no body) | body | body by class: calls (vertices) and path |
|---|---|---|---|
| F28, shipped pack | 174 | 25 | translucent 8.0 CPU guard cut (577), 6.7 plain (468), 6.3 list; lit 1.6 guard cut (1,336), 2.2 list, 1.2 plain; skinned 7 GE (10.2k) |
| F28, field world packets | 189 | 10 | translucent 5 list (170), 1 packet; lit 4 packet (2.2k), 1 plain; skinned 7 GE (10.2k) |
| F20, shipped pack | 114 | 27 | lit 8.4 guard cut (10.3k), 1.4 list; translucent 2.6 guard cut (1.2k), 9 list; skinned 9 GE (16.2k) + 1 into the shadow camera texture |
| F20, field world packets | 128 | 14 | translucent 8 list (270), 1 plain; lit 0.6 packet; skinned 9 GE (16.2k) + 1 shadow texture |
| Junes (no world packets in either pack) | 208 | 27 | still 4 plain (273, sp_why 4 and 9); moving 3 plain (150, sp_why 4); lit 4 plain (12); env 4 plain (80); translucent 2 list, 4 plain; skinned 8 GE (12.9k), shadow texture 2 GE (3.7k) |
| battle 512 (arena packed) | 40 | 12 | lit 11 packet (1.3k); env 1.5 plain; moving 1 plain; fx_direct 1 (89); skinned 1 GE (3.9k) + 1 shadow texture |

With field world packets, the CPU guard cut is gone from the body in both Heaven fields. What is left, by class:

- **Skinned characters**: the most vertices of every scene, 7-9 bodies a frame (PSP b616: ~250 us each with the skin
  list hit). They already have a prepared descriptor: `SkinGeometry` (built once, kept on the memory stick) plus the
  recorded `SkinList`, whose replay rewrites only the bone words and CALLs (skin.h `draw_skinned_ge`). That is
  Xenosaga's `GeMeshEntry`. Two gaps:
  1. a second instance of the same geometry in a frame never replayed (`misses twice`: 3 a frame in Junes, 9 in
     field 63); see section 10;
  2. the shadow camera texture pass refuses skin lists (`!rtt_target`), so the characters drawn into the field shadow
     (Junes 2 a frame, 3.7k vertices) rebuild their GE words every frame.
- **Translucent static geometry**: reason 4 (no packet). The pack tool skips "translucent prelight or truncated
  attributes" (2,738 entries in the shipped pack), and at run time `static_pack_try` refuses unlit translucent
  materials even on a world packet (reason 11), because the late translucent pass (`translucent_defer`) copies
  vertices and a packet draw cannot be deferred that way. They take prepared lists (one CALL), so they are cheap
  already; what they cost is the body around the CALL.
- **Unpacked fields** (Junes, every field outside F020/F028/F044 in this pack): reason 4. The all-field pack covers
  them (section 9).
- **MatFX env, rigid**: Junes 4 a frame through the plain path with the CPU env pass (reason 0: the pack refuses env
  maps; the env list refused them). Small (20 vertices); why the env list refuses them is open.
- **fx_direct** (effects rebuilt every frame) and **moving rigid** props: one or two a frame, small.

Lit static geometry is not a gap: the world packets carry s8 normals (`lit` entries) and `static_pack_try` takes lit
packets, translucent ones included.

## 9. Memory

From the pack indexes (`p4static.json`; entry bytes counted per field file):

| pack | file on the memory stick | field entries | of them world packets | largest group | skipped: translucent prelight / UV rebase |
|---|---|---|---|---|---|
| shipped (`build/psp_dist`) | 93.7 MB | | battle arenas only | | |
| F020/F028/F044 as world packets (`build/flat_world`) | 106.4 MB | 13,383, 49.8 MB | 862, 5.7 MB | 1.49 MB | 2,738 / 852 |
| every field (`build/flat_allfields`, `--world-path FIELD/PACK/`) | 145.2 MB | 17,465, 77.8 MB | 15,715, 72.8 MB | 1.91 MB | 894 / 102 |

- The world form takes geometry the local form skips (translucent prelight, UV ranges that need rebasing; the
  skipped counts above), so the all-field pack covers more of each field, not only the same entries
  in another form. That is why it is +39 MB of file and not the +9 MB that the bytes a triangle alone predict
  (world packets 38.0 bytes a triangle against 31.7 for local entries).
- The run descriptors are most of the per-triangle difference: a box (6 floats) and two words for each 8-triangle
  run (`BATCH`, 32 bytes), ~4 of the ~6 bytes a triangle.
- The file repeats a geometry in the group of every disc file that holds it (one read per file): 106.4 MB of file
  for 66.7 MB of unique entries.
- Pass `FIELD/PACK/` without a leading slash: Git Bash turns `/FIELD/PACK/` into a Windows path, and the first build
  of this pack matched nothing.

Run time, PPSSPP (same boot, same route; arena 8 MB, in the 64 MB model's extra RAM):

| scene | pack groups held, shipped / world | static lists, shipped / world | arena peak, shipped / world |
|---|---|---|---|
| F28 | 416 KB / 978 KB | 263 KB / 229 KB | 4,341 KB / 4,274 KB |
| F20 (after F28) | 416 KB / 1,917 KB | 279 KB / 154 KB | 5,291 KB / 5,089 KB |
| Junes | 632 KB / 2,283 KB | 252 KB / 252 KB | 3,828 KB / 5,268 KB |
| battle 512 | 632 KB / 2,451 KB | 44 KB / 110 KB | 4,053 KB / 5,649 KB |

Same route with the all-field pack: F28 978 KB held, peak 4,275 KB; F20 1,917 KB, 5,194 KB; Junes 2,408 KB, 5,105 KB
(largest free 2,060 KB); battle 2,576 KB, 5,763 KB (largest free 1,708 KB). No group refused, none freed.

- The groups are larger, but the guard path's lists and records go away: inside the field the peak is the same or
  lower.
- Groups stay after their field until their room is needed (by design, b585), so the held total grows with the trip:
  2.45 MB after four scenes, against 0.6 MB with the shipped pack. That is the difference at Junes and in the battle,
  not a leak. The largest free block falls to 1.5-2.0 MB (field 63: 1.49 MB, arena used 6.1 MB), and the all-field
  pack's largest group is 1.91 MB. A load that does not fit evicts held groups (`freed`); one that still does not fit
  is refused and its atomics draw through the body, correct but slower. Fragmentation is the risk to watch, not the
  total: a long trip through big fields with the all-field pack needs a device check of `refused`.
- Duplication: for a world-packet field the RenderWare arrays stay (collision reads them), and the packet replaces
  the prepared entry and its run-time list. No third copy.
- Loading: PPSSPP read F20's 11 groups (939 KB) in 38 ms on the disk thread while the field loaded. Until a group is
  in, its atomics take the body (correct). The PSP's memory-stick read time for a 1.4 MB group is a device number.
- 32 MB models: the port does not run on them (52 MB in use, [memory_audit_b585.md](memory_audit_b585.md)); all
  numbers here are for the 64 MB models. Heap headroom there is ~11.6 MB outside the arena.

## 10. Prototype: one skin list per same-frame instance (`p4_skin_instances`, b761)

`SkinGeometry.list` becomes a chain: the first instance drawn in a frame takes the first list, the next one the next,
up to `p4_skin_instances` more. Each list keys and replays as before (its own bone words, its own three buffers), so
the GE words are the ones the first instance's list would carry. `sk_keep` records into the chain slot, `sk_free`
frees the chain. 0 (default): one list a geometry, exactly as before.

PPSSPP, frozen animation for the pictures, then 256-frame windows:

| scene | misses twice / instance hits a frame, off | on | memory of the extra lists |
|---|---|---|---|
| Junes West Entrance (`p4_skin_instances` 8) | 3 / 0 | 0 / 3 | 37 KB |
| field 63 room 1 (128) | 9 / 0 | 0 / 9 | 49 KB |

Pictures off / on / off with animation frozen: Junes differs only in the FPS overlay and the rain particles (off
against off: 389 pixels; on against off: 2,836, the same places); field 63 only in the overlay. The cost is a few KB
a crowd member. What it saves (a full skinned draw rebuilt every frame, against a bone-word rewrite and a CALL) is a
PSP number: arm for the device session: `p4_skin_instances` 0 / 8 at Junes and field 63.

### 10b. Skin lists in the shadow camera texture (`p4_skin_rtt_list`, b761)

With `p4_skin_instances` on, a skinned character drawn into a camera texture (the field shadow) may keep a list
too: it is one more instance list, keyed by the shadow camera (`rtt_target` was refused before). The chain walk
takes the first unused list with the same key and camera, so the main and shadow lists do not swap and re-record.
Junes (all-field pack, `p4_skin_instances` 8): skin list hits 8 -> 10 a frame, the shadow pass's 2 skinned draws
replayed instead of rebuilt; lists 37 -> 70 KB. Pictures frozen off / on / off: only the overlay and the rain differ,
nothing at the shadows. 0 (default): as before.

### 10c. Packets that still take the body

The census's "pack" path counts packet draws that went through the body: F28 4 a frame, Junes (all-field pack) 6,
battle 512 11-13. world_direct.h learns WD_PACK only from a crossing draw or a world-keep replay. The rest, by
`world direct top`:

- reason 60, culled by the packet's box while RenderWare's sphere test passes: battle 512 14 a frame, Junes 2. That is
  `p4_world_learn_out` (b555), kept off because the tank battle (7 a frame) showed no gain on the PSP; battle 512 has
  twice as many, so it is worth one more device arm.
- reason 62, drawn whole with no world keep: Junes 1 a frame (`wd_watch && world && !whole` notes only crossing
  draws). Small; not changed.

## 11. Proposal: consolidate on the descriptors that exist

There is no new renderer to write. Every class already has a prepared-once descriptor and a direct GE emitter:

| class | descriptor (prepared once) | per-frame emission | where |
|---|---|---|---|
| static field geometry | world packet (offline, P4ST_WORLD) | run boxes, inside runs as PRIM ranges, crossing runs cut | `static_world.h`, WD_PACK |
| static, no packet; rigid props | static list (from the mesh cache at run time) | matrix, the light and material words (b895), CALL | `static_list.h`, WD_CALL |
| instances of a prop | instance memo | matrix + CALL | `sl_memo_try` |
| skinned characters | `SkinGeometry` (memory-stick cache) + `SkinList` | bone words + CALL | `skin.h` |
| MatFX env, rigid | env list over its vertex copy | CALL after the base | `env_list.h` |
| effects rebuilt every frame | none (rebuilt by design) | `fx_direct.h` | |

The GE state shadow exists too (`gs` and the state cache, [draw_state.md](draw_state.md)): each CALL ends with
`sl_forget` / `replay.valid = 0`, so the shadow is kept honest after a list. What is not uniform is the *walk*: the
field OT passes (world_direct.h) and clump callbacks (`p4_clump_direct`) run flat arrays of learned entries, but
skinned atomics, camera-texture passes and shadows always enter the general body. The body's per-atomic code (~8.5 KB
for a list hit, [cpu_frame_b616.md](cpu_frame_b616.md)) evicts itself from the i-cache for the next atomic. That is the
"only efficient when caches hit" part that remains.

Order, each step behind its own switch, the old path kept:

1. **World packets for every field** (offline only): `--world-path FIELD/PACK/` (`build/flat_allfields`). No code;
   145 MB on the memory stick (+39 MB), arena as measured above. Needs the device A/B the other agent is running for
   Heaven before it is the default.
2. **`p4_skin_instances`** and **`p4_skin_rtt_list`** (done, off): device A/B.
3. **Skinned atomics on the direct path** (WD_SKIN): a learned WdEntry keeps the `SkinGeometry` and calls a slim
   function (bones, guard spheres when `p4_skin_guard`, list replay or record) without `atomic_render_body` and
   `atomic_draw`. Same words; only the body's prologue goes. Worth it only if the device shows the body's share of
   the ~250 us is real: measure the split first (`p4_prof_clock` sections `sbones`, `sdraw` against the body total).
4. ~~Skin lists in the shadow camera texture pass~~: done as `p4_skin_rtt_list` (10b). With `p4_shadow_lod` on, the
   shadow pass takes another geometry entry, which keeps its own lists.
5. **Translucent world packets**: defer a packet as words (matrix, state, CALL to its run list) into the late pass
   instead of a vertex copy; packets are immutable, so the deferred CALL stays valid. Then the pack tool can stop
   skipping translucent prelight (2,738 entries) once their attributes fit.
6. Only after 1-5 are measured: drop the run-time static list where a world packet exists (memory audit plan item 4).

Not proposed: a global "one loop for everything" rewrite. The game's draw order (OT passes, clump callbacks,
translucent late pass, camera textures) decides when each atomic is drawn; the descriptors above slot into those
walks as they are.

## 12. Device session additions (for the agent with the PSP)

Superseded by `docs/flat_render_device.md` (b769, earlier b764: exact builds, script `tools/psp_flat_b764_ab.sh`, counters, long-trip memory
results, pass criteria). The list below is kept as written for b761.

- `p4_skin_instances` 0 / 8, then 8 with `p4_skin_rtt_list` 1: Junes West Entrance (field 9 room 4), field 63 room 1
  (a crowd); frame and CPU, picture (the field shadow under the characters).
- `p4_world_learn_out` 0 / 1 in battle 512 (14 box-culled packets a frame through the body).
- The all-field pack (`build/flat_allfields`) against the shipped pack: Junes West Entrance standing and running, the
  food court; check `static pack groups` (refused, freed) and the arena's largest free block after a long trip. Junes's
  wire carts differ in edge pixels (s16 positions, as F28's gate bars): judge on the device screen.
- 2 MB and 4 MB eDRAM: groups copied to eDRAM (`p4_vram_*`) are off by default; nothing here changes eDRAM use.

## 13. Group lifetime at scene boundaries (`p4_group_scene`, b766-b770)

Details and numbers: `docs/flat_render_device.md`, session 2. Steps, all kept:

- b763 `p4_static_group_trim`: react to arena pressure. It works, but it responds to exhaustion while frames are drawn.
- b766: release at game sequence changes, freeing groups not drawn since the boundary. It released almost nothing
  (PPSSPP long route: held 3.3 MB, largest free 137 KB). The old scene draws on through its fade-out, and
  field-to-field changes keep the sequence.
- b768: the test becomes "file not opened since the boundary" plus "not drawn for W frames". A same-room revisit
  opens its file again during the load, so its group stays.
- b769: the start of each field load (`.p00`) also starts a boundary. 13 releases in the long route, held 0.3-2.2 MB,
  no group refusals; with the trim as well, no arena refusals.
- b770, debug and measurement only: `p4_group_quarantine` N holds a group released by either policy, filled with 0x7f,
  for N frames and checks it for late writes before freeing it. It holds them rather than checking freed blocks, because the
  arena reuses freed blocks within frames and writes its own links into them. `group scene:` lines time the GE
  drain and the release apart, and `group reload:` lines count what revisits pay. The architecture is unchanged: the
  rendering layer's only input is still `p4_render_scene_boundary(starts)`.
