# PSP A/B of b566-b569, memory pressure, cache-miss profile (2026-11-30, b569-b571)

Real PSP at 333 MHz over PSPLink, hitch log off, every arm one `tools/psp_probe_ab.py` call (4 hwperf windows, the
first dropped), the on-screen FPS overlay (`fps_tenths`) peeked 3 times during each arm. Rounds interleaved
(base, arm, arm, ..., base, ...). Unprofiled numbers and profiled (`profmode t`) numbers are never mixed.

## Results and decisions

Tank battle (encounter 578 started from Heaven: 3 tanks, command menu idle), 3 rounds, frame time per present
(`hwperf`), mean of the 3 rounds:

| arm | frame ms | vs base | overlay FPS | shadow pass ms | decision |
|---|---|---|---|---|---|
| base (b569 defaults: arc 1, vfpu 1) | 44.03 | | 23.0 | 4.5 | |
| `p4_capsule_arc 0` (b548 fan loop) | 44.25 | +0.22 | 23.0 | | b566 arc stays **on** (proven) |
| `p4_capsule_vfpu 0` (scalar pieces) | 44.34 | +0.31 | 23.0 | | b567 VFPU stays **on** (proven) |
| `p4_bone_blocks 1` | 43.64 | -0.39 | 22-23 | | **on by default since b570** |
| `p4_capsule_atest 1` | 44.06 | +0.03 | 22-23 | | no gain; kept, off |
| `p4_shadow_silhouette 3` | 43.71 | -0.32 | 23.0 | 3.5 | different shadow; +280 KB heap; off, user's call |
| `p4_capsule_ellipse 1` | 43.37 | -0.66 | 22-23 | 3.8 | ellipses, not capsules; off, user's call |
| `p4_capsule_max 7` | 42.26 | -1.77 | 24 | | fewer pieces; off, user's call |
| `p4_capsule_max 12` | 42.30 | -1.73 | 24 | 3.1 | fewer pieces; off, user's call |
| `p4_capsule_max 16` | 42.44 | -1.59 | 24 | | fewer pieces; off, user's call |
| ellipse + max 12 | 42.27 | -1.76 | 24 | | off |
| all (bones + ellipse + max 12 + atest) | 42.08 | -1.95 | 24 | | |

Every arm's 4 windows were within ~0.5 ms of each other. The shadow pass column is `p4_capsule_stats` (its own
timers add a little). Mask screenshots of fans / ellipse / max 7 / max 12 / sil3 for the user's review:
`mask_*.png` in the session folder, side by side in `masks_row.png` (the masks were taken at different animation
moments). Bone blocks: `vis_base.png` vs `vis_bones.png`, same picture.

Other scenes, 3 rounds each:
- **Heaven field** (no capsule shadows are drawn there: `capsule shadow draws 0`): bone blocks CPU 30.86 -> 30.58 ms,
  all 30.50; 30 FPS in every arm.
- **Junes West Entrance** (b569, after the pressure test below, 67 ms frames): bone blocks 0 (61.99 vs 62.26 ms CPU).
- **Tank battle, F240 arena (one tank), profiled b571**, 2 rounds: bone blocks off 57.4 / 57.3 ms against on 56.9 /
  57.0 ms (-0.45); heap ~30 KB more free with blocks on.
- Margaret dialogue: not measured this session (no route to it from save 3 in this session).

Memory: arena and heap equal across arms within 50 KB, except sil3 (+280 KB). Bone blocks free ~25-30 KB.

### Why "all" saves 2.6 ms of CPU but only 1.95 ms of frame

Frame = `cpu_us` + `ge_wait_us` + present: base 43.80 + 0.15 + 0.08 = 44.03 ms; all 41.19 + 0.75 + 0.10 = 42.04 ms.
The GE wait grows 0.6 ms: with the reduced shadows the CPU is sometimes ready before the GE has finished the previous
list. A "9.4 ms earlier" figure from the `p4_timeline` median was an artefact: the 64 TL lines are printed inside the
probe's first window (that window ran 52 ms instead of 44: the printing), and `present` is timed from the previous
drawn frame's queue, so it is bimodal (~40 ms, or ~70 ms with a skipped tick inside) and its median jumps between
the modes. The one-tick mode (p10): 41.6 -> 39.2 ms, matching hwperf. Do not quote the TL median.

## Memory pressure and the b564/b565 A-pose fixes

`p4_probe_bind_pose 6` (the arena refuses every block over 9 KB, as b529's full arena did):
- **Held in a running scene** (Junes, everything cached): no effect (36.7 ms, 0 CPU skinning).
- **Scene loaded under pressure** (Junes reloaded with the probe on, b570): 8 characters skinned on the CPU (`skin cpu:
  build_failed 2048` a window), **0 bind-pose draws, 0 unskinned draws**, characters walking in their poses
  (screenshot `junes_p6_shot.png`), no crash; 142 ms frames (7 FPS) because the mesh cache also rebuilt ~12,000
  meshes a window. GE builds retried every 256 frames (`failed 4 retried 4`).
- **After the probe is released**: the models go back to the GE skin path (`skin cpu` 0), but the frame stays at
  52 ms (19 FPS) against 36.5 ms fresh (b569 run: 67 ms against 36.5), **and a reload of the same field does not
  recover it**. Arena 7.0 MB used against 5.0 fresh, largest free 1.0 MB, heap free 1.1 MB against 3.2; the mesh cache
  holds 1.56 MB against 0.24 MB; a world packet that could not be learned under pressure stays on RenderWare's body
  (`world direct not kept: multi` 768 -> 4864 a window, one geometry v991 ~3.9 ms a frame). **Open bug**: memory
  taken while the arena was refusing is not given back, and failed world-direct learning is not retried. The A-pose
  itself is fixed (b564/b565 confirmed on the device); performance after memory pressure is not.
- Over today's runs (b569-b571: Heaven, two battles, Junes, ~50 scene changes): `lazy frame lost` 0, `bind pose:`
  0, `drawn unskinned` 0; `bones out` only as parked/NaN bones of hidden models (one window each, as b564 described).

## Where the frame goes: profiled tank battle (b571, `profmode t`, F240 arena)

b571 adds `mem_k` (memory stall), `imiss` and `dmiss` to the `hwtask` and `hwot` rows (`port/prof.h`). Profiled
frame 53.6 ms (unprofiled ~44): **memory stall 25.9 ms (48%)**, 50,000 instruction and 51,000 data cache misses a
frame. Per frame, 2 rounds of base:

| row | ms | self ms | mem stall ms | imiss | dmiss | what it is |
|---|---|---|---|---|---|---|
| mainDraw (drawOt) | 42.8 | | 20.0 | 42,400 | 41,500 | the OT flush (`sdkOtFlushBuckets`) |
| OT 0x05 (6 nodes) | 12.0 | 9.1 | 4.3 | 9,000 | 8,800 | bucketed models (`KClumpDrawBuckets`: the arena), our world packets inside (`wpass` 11.9, `wdir` 8.0, `wemit` 7.4, `gclip` 3.7) |
| OT 0x109 (5 nodes) | 8.6 | 0.5 | 4.2 | 11,500 | 7,900 | whole clumps (`RpClumpForAllAtomics` + `K_Clump_RenderAtomicIfVisibleCb`): the party and the enemy, atomic by atomic |
| OT 0x1c (5 nodes) | 6.6 | 4.7 | 3.5 | 6,700 | 9,700 | `mdlUpdateDrawState` per model (`dstate` 6.55: pose, visibility, capsule shadows) |
| OT 0x0a (1 node) | 4.5 | 0.05 | 2.3 | 2,000 | 4,600 | `func_003c9d00`: the world sectors (`sector` 4.4) |
| draw scene (linkOt) | 3.1 | 3.1 | 1.75 | 2,100 | 2,600 | `resrcMngRenderTask`: builds the OT every frame |
| skipped ticks, all | ~3.6 | | ~1.6 | | | logic-only ticks |

Content and call hierarchy (decompilation):
- `resrcMngRenderTask` walks the scene's resource lists every frame (effects, field resources, field models,
  characters sorted by `qsort` on distance, NPCs, objects), takes a fresh `PrimQueueNode` per entry from the frame's
  node pool and appends it to an OT bucket. For each model `mdlQueueModelForDraw` **advances the model's animation
  (`mdlAdvanceModel`)**, then queues node 0x1c (draw-state update), and node 5 (a model with draw buckets) or 9 (a
  model without: whole clump) or 0x1B (translucent), then the model's effects and attachment layers.
- Node 5 (`movieNativeDrawPass1..3`, misnamed in the decompilation) walks the model's bucket lists three times by
  blend group; per atomic: `RwCameraFrustumTestSphere` on the atomic's world sphere (recomputed per call by
  `func_003bfae0`), and for bucket 5 a frame-tree walk (`func_003c21e0` with `K_Clump_CheckSentinelFrameCb`) every
  frame, then the atomic's render callback.
- Node 9: per atomic `K_Clump_RenderAtomicIfVisibleCb` -> render callback (GE skin, skin lists, guard): code-heavy,
  the highest i-cache miss count per ms (11,500 misses in 8.6 ms).

### Can the OT linking be cached?

`linkOt` itself is 3.1 ms (1.75 ms of it memory stall), but it is not only linking: it runs the animation advance
and effect updates of every model, so it cannot be skipped wholesale. What could be cached, by measured size:
1. **Node 0x109 atomics** (8.6 ms, half stall, mostly i-cache): record each skinned clump's per-atomic draw (skin list
   CALL + state) once and replay it while the clump's atomic set and flags are unchanged, as the world packets do for
   node 5. The i-cache misses come from running the whole RenderWare atomic path per atomic.
2. **Node 5 per-atomic work**: the sphere test needs the world sphere recomputed and the sentinel frame walk repeats
   every frame for unchanged hierarchies; caching the sentinel result per geometry and the sphere per frame epoch
   removes repeated walks (size unknown: the next profile should time it).
3. **The OT build**: a signature of the resource lists (pointers + flags + count + sorted order) could replay last
   frame's bucket appends, but the appends are cheap next to the model and effect updates inside; expected gain
   below 1 ms. Lowest priority.

Nothing of this is implemented yet: breakdown first, as asked.

### b590-b593: what list 0x109 is in this battle

Profiled again (b590, same battle): OT 0x109 8.5-9.1 ms, 48 atomics a frame. **GE skinning is 2 calls and 0.47 ms of
it**, so a record/replay of skin lists would save at most that. The rest is the tank: rigid atomics with a MatFX
environment map, whose second pass computed sphere-map coordinates and colours for 2,788 vertices a frame on the CPU.

- b591, the pass on the GE (normal-based texture matrix, as `skin_env_ge`): tested and removed. The camera's view matrix
  holds the view window's scale, so the rotation never has one length; the GE normalizes before the matrix, the CPU
  formula after it. All 5,376 draws of a window were refused, and the unused vertex copy cost +0.7 ms. (The same holds
  for `p4_matfx_env_ge` on skinned characters: its coordinates are not exactly the CPU formula's. The user judged that
  picture the same in b542.)
- b593 `p4_matfx_env_vfpu` 1: the same loop on the VFPU, the colour once per run of equal prelight. PSP, tank battle,
  3 interleaved rounds: on 44.26 / 44.06 / 44.10 ms, off 46.26 / 46.26 / 46.31 ms (**-2.1 ms**). Device check: 44,608
  vertices, UV difference below 1e-6, colour differences 0.
- OT 0x05, 12.0 ms profiled: `wdir` 8.0 (of it guard clipping `gclip` 3.6) and atomic bodies 2.9, so the bucket walk,
  sphere tests and bone-tree check together are at most ~1.1 ms. `linkOt` is 3.2 ms with the animation and effect updates
  in it. Neither was changed.

## Builds

- b569: the A/B (all experiments off).
- b570: `p4_bone_blocks` 1 by default.
- b571: b570 + miss columns in `hwtask`/`hwot` (profiling builds only).

## Memory recovery after pressure (b572-b576, in progress)

Test: Junes, `p4_probe_bind_pose 6` poked, then a battle trip so Junes loads under pressure, probe released, arms
right away and 60 s later, then another trip; three cycles a build (a local session script).

Found and fixed (each on by default, switch to turn it off):
- `p4_cache_trim` 240 (b572, mesh.h): mesh-cache entries idle for 240 frames are freed. Before, dead entries from
  the CPU-skinned characters were only reused, never freed: 1.47 MB held after the pressure; now trimmed (233 + 136
  entries, 1.39 MB freed within ~10 s).
- `p4_swizzle_retry` 1 (b572, rwsky.c): a native texture whose swizzle found no memory is swizzled again later.
  (No case seen in the tests: noted 0.)
- `p4_copy_retry` 128 (b572, clut32.h): a clut32 / swz copy refused for memory is tried again; before, the refusal
  lasted the raster's life. Seen: refused 1, retried 1 per pressure load.
- `p4_static_group_retry` 128 (b574, static_pack_runtime.h): a static-pack group refused for memory is loaded again;
  before, until the game opened the file again (`sp_why 4`, Junes' instanced geometry on RenderWare's body).
- Far stand-in builds refused are tried again after 512 frames (b574, far_lod.h).
- Not a port bug: the scene launcher crashes going from a town field straight to a dungeon floor
  (`FldAI_ChaserUpdate` -> `FldFrameTask_GetTileX`), with or without pressure. Battle trips are used instead.

Results (b575, Junes, frame ms / CPU ms):

| phase | cycle 1 | cycle 2 | cycle 3 |
|---|---|---|---|
| fresh | 37.1 / 36.4 | | |
| loaded under pressure | 151 / 151 | 151 / 151 | 152 / 152 |
| released, right away | 56.6 / 55.3 | 51.0 / 50.2 | 54.0 / 51.1 |
| released, 60 s later | 53.1 / 51.8 | 51.0 / 50.1 | 52.3 / 50.8 |
| after the next field load | 39.7 / 37.8 | 39.7 / 37.9 | 39.8 / 38.0 |

No crash, no A-pose, characters back on the GE in every cycle. Still open:
1. Until the next field load the frame stays ~51 ms: the instanced geometry (v991, 16 copies) now gets its pack
   entry back but is refused for its texture's alpha (`sp_why 15`, alpha min 0 after the pressure, 255 fresh).
   b576 logs the texture name and alpha range of every such refusal; not run yet.
2. The arena grows ~300 KB per battle trip, also without pressure (control: 4.80 -> 5.41 MB after one trip; b575
   cycles 4.79 -> 5.22 -> 5.42 -> 5.71 MB). Needs a `p4_memstat` boot (per-site arena census) to name the holder.

### b577-b581 (arena growth, the carts after pressure)

- Arena growth on battle trips found with `p4_arena_sites` (b577, pokeable per-caller census): the field's
  direct-path list arrays (world_direct.h `wd_at`) were never freed, a slot kept its array for the next owner;
  +250 KB a trip. `p4_wd_trim` 300 (b578) frees a list idle for 300 frames. b580, three trips without pressure:
  arena 4616 -> 4949 -> 5020 -> 4995 KB (flat after the first battle; before: 4792 -> 5422 -> 5692 -> 5865). The
  rest is bounded caches (static lists, guard boxes, capsule rigs). No hitch over 80 ms logged in those arms.
- The carts after a pressure load (v991, 16 copies, `f009_004_cart`, a texture with real alpha): not a texture
  classification error. Their geometry is in two pack groups; the first loaded slot won, and after the pressure that
  was a plain entry (alpha-tested, refused) instead of the world packet. b579: a world packet wins the lookup, and
  entries on a plain packet look again when a group arrives. b580: still split into per-mesh lists, which lasted
  the entry's life; b581 `p4_static_split_retry` tries a split atomic as one list again (256 frames, doubling to
  8192). b581 verification running.

### b582-b583 (the slowdown after pressure is GE bus traffic; one flush when pressure ends)

b581 on the PSP (`cycle3.sh`, Junes, 3 cycles, unprofiled): released 51-54 ms, 60 s later 50.7-54.5 ms, after a field
reload 38.7-39.7. The carts were not the cause: the slowdown stayed with the carts on their packet.

- b582 `p4_anim_tracks_retry` 150: a track build refused under pressure left a marker that was found (and kept fresh)
  every tick while the animation played, so it was never built: 5 animations on tracks instead of 6, retail key walk
  11,076 keys a window against 22. Now rebuilt after 150 ticks (doubling to 32x). PSP b582: tracks recover (walked
  20, nodes as fresh), **frame unchanged** (50.9-54.1 ms released).
- Where the time went (b582, `profmode t`, released vs reloaded): every section 12-35% slower per call, with the
  **same i/d-cache miss counts but ~35% more stall cycles** (`geskin` dmiss 7178 vs 7084, mem 1350k vs 995k). Main
  thread 91% busy, no other thread running (`thinfo` run clocks). `p4_exp_scissor 1` (no GE fill): released 38.1 vs
  reloaded 35.3 ms CPU, the gap 11.7 -> 2.8 ms. So the GE reads much more memory after a pressure load and slows the
  CPU's misses through the shared bus. Textures are the same (`p4_tex_census`: same rasters, same mip levels).
- A poked `p4_cache_flush_pending` (load release: 1.84 MB, static lists 1.49 MB) took the released state 56.8 ->
  49.3 ms profiled and the GE wait 2.3 -> 0.06 ms: what was built while memory was refused (lists recorded in their
  fallback shape, split meshes, entries on RenderWare's body) is the extra GE traffic.
- b583 `p4_pressure_flush` 300: 300 frames after the last refused arena block or heap request, every cache and the
  static pack groups (`p4_pressure_flush_groups` 1) are released once with the GE idle and rebuilt; at most once per
  episode, the next one at least 1800 frames later (doubling to 28,800). `p4_flush_now` 1/2 (poke) for tests.

b583, Junes, 3 cycles (frame / CPU ms, overlay FPS):

| phase | cycle 1 | cycle 2 | cycle 3 |
|---|---|---|---|
| fresh | 36.8 / 36.1 (27.8) | | |
| released (the flush lands inside this arm) | 50.7 / 48.6 | 49.1 / 46.6 | 50.5 / 48.1 |
| released, 60 s later | **40.6 / 38.6** (24.9) | **42.2 / 39.2** | **41.2 / 39.1** (22.6) |
| after the next field load | 38.9 / 36.3 (26.1) | 38.9 / 36.0 | 39.3 / 36.7 (25.7) |

The flush itself: one ~55 ms stall (1.96 MB of caches and groups), no hitch over 80 ms logged in the arms after it.
Arena 4.5-4.8 MB, flat over the cycles. Still open: released+60 s is 1.7-3.3 ms above a reload.
