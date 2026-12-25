# Render pipeline: deferred command generation (b531-)

Where the frame's drawing work is decided and where its GE words are written, what is already deferred, and the
order in which the remaining paths move behind compact prepared records. Deferred *command generation*, not deferred
shading: the fixed-function GE model, the game's draw order and its render states stay as they are.

Numbers: **PSP** = real hardware at 333 MHz, build and scene named; **PPSSPP** = correctness and counts only.

## The frame as it is

P4 already separates logic from drawing at the top level. One drawn tick runs:

1. Game tasks (field, events, AI, collision, camera).
2. `draw scene(linkOt)` (`resrcMngRenderTask`): every model is queued (`mdlQueueModelForDraw`), which **advances
   its animation** (`qmodel` -> `aadv`, `alayer`, `kadd`, `kmat`), and the ordering table (OT) is built.
3. `mainDraw(drawOt)` = `sdkOtFlushBuckets` (retail `k_clump_inferred.c`): the OT nodes in order. Each node is a
   start callback (game code), a command and an end callback. Commands: 1 clear, 2/3 render and Sky state, 4 one
   atomic, 5-8 a field clump's material-category passes (`movieNativeDrawPass1/2/3`, ours in
   [world_direct.h](../port/world_direct.h)), 9 a clump's atomics, 10 the world, effects and 2D after them.
4. Present (double-buffered command lists, `p4_list_double`; [ge_frame.md](ge_frame.md)).

So "game logic / animation -> traversal -> command queue -> backend" exists at the phase level. The interleaving
that costs is **inside step 3**: for each node the CPU runs game callback code, RenderWare accessors
(`RpAtomicGetWorldBoundingSphere`, `RwFrameGetLTM`, material walks), our decision code (`atomic_render_body`: env,
instancing, memo, stand-in, static-list lookup and keys) and the GE emission, one atomic at a time. The code of all
of it is far larger than the 16 KB instruction cache.

### Where step 3 spends it (PSP, b481, Heaven 10th Paradise, standing, profiled)

From `build/psplink_b481/experiments/d1a.log` (cycles a frame; profiled, so only against profiled numbers):

| Part | Mcycles | imiss | dmiss | Note |
|---|---|---|---|---|
| whole frame | 12.0 | 37.0k | 31.0k | 6.9 M of it memory stall (`mem_k`) |
| `mainDraw(drawOt)` | 7.6 | | | the OT flush, step 3 |
| `draw scene(linkOt)` | 2.9 | | | step 2: animation lives here (`qmodel` 3.0 M incl.) |
| field passes `wpass` | 3.9 | 13.3k | 11.4k | 175 direct entries + 49 bodies |
| of it direct entries `wdir` | 1.2 | 3.9k | 2.3k | ~6.9k cycles an entry: sphere/matrix/key checks |
| of it the emission `wemit` + `wflush` | 0.48 | 1.3k | 1.5k | BASE/CALL + model matrix |
| atomic bodies `atomic` (49 calls) | 2.9 | 9.4k | 9.2k | ~59k cycles each |
| characters `geskin` (7) | 1.05 | 1.0k | 4.7k | bone matrices from scattered `RwFrame`s (`sbones` dmiss 2.5k) |
| 2D (117 draws) | 1.14 | 6.1k | 2.1k | `2state` 0.47 M: state per draw |
| particles `ptank` (3) | 0.18 | | | |

What this says about a generic deferred queue:

- The emission is already small (0.48 M of 3.9 M in the field passes). b481's `p4_world_defer` moved only that part
  and gained ~0.4 ms (imiss 38.2k -> 36.6k). Moving GE word writing elsewhere cannot gain more than it costs.
- The cost is in deciding: bodies that run every frame (~59k cycles each) and the per-entry checks of the direct
  path. A command queue pays only where it lets a body be skipped: a draw has to become a *record* (prepared list +
  matrix + the keys that say it is still valid) that the next frames use without RenderWare.
- So the "compact render command" of this design is the existing `WdEntry` (node, list, model and GE model matrix,
  keys, sphere; [world_direct.h](../port/world_direct.h)), extended path by path. No second command layer with its
  own copy of state is added: it would add the memory traffic it is meant to save.

## What is prepared and deferred today

| Path | Record | Emitted as | Taken when |
|---|---|---|---|
| Static atomics | static list ([static_list.h](../port/static_list.h)): own words + RET, s8/s16 strips, BOUNDINGBOX/BJUMP | model matrix + BASE/CALL | keys match (state, materials without RGB, rasters, camera; fog and light are sent with the draw since b894, b895) |
| Field passes | `WdEntry` per bucket node | queued and emitted per run of direct entries in retail order (`p4_world_defer`, b481) | entry keys match; body every 32 frames for materials |
| Static pack (b530) | pack packet: GE templates in the group block ([static_pack_runtime.h](../port/static_pack_runtime.h)) | **b531**: one recorded list of state + template CALLs | same keys as a static list |
| Instances | instance memo (same geometry, same frame) | BASE/CALL | `sl_memo_try` |
| Characters | skin list per character ([skin.h](../port/skin.h)), bones patched into 3 buffers | CALL | `p4_skin_list` |
| 2D | state cache (`p4_2d_cache`) | words per draw | ([native_ui_perf.md](native_ui_perf.md)) |

Ordering, state and lifetime rules every record follows (they are the requirements of a deferred path):

- **Order**: a record is emitted in the game's order; queued direct entries are flushed before any body draws
  (`wd_flush` before `wd_learn`), and at the end of each bucket list.
- **State**: a recorded list starts from a forgotten state shadow (`sl_forget`) and the shadow is forgotten again
  after its CALL; render/Sky state, pixel mask, fog, switches (`sl_bits`), lights and rasters are its keys.
- **Lifetime**: a list the GE may still read is buried for 4 frames (`sl_bury`); textures/palettes of destroyed
  rasters are freed after the GE finished the list (b494); a direct entry is used only while its OT node still
  holds the same atomic, frame and geometry (b529, issue #24); a pack group is freed only after 8 undrawn frames.
- **GE call depth**: the GE keeps two return addresses (RADR1/RADR2). Frame list -> prepared list -> pack template
  is the deepest nesting allowed; a recorded list may not CALL anything that CALLs again.

## b531: pack geometry as recorded lists (migration step 1, static world)

b530 turned on the static pack. `static_pack_try` drew every frame through the per-mesh path (light state,
mask, raster bind, template CALL per mesh) and never told the direct path what it drew, so every pack-covered
atomic took RenderWare's body every frame: PPSSPP, Margaret route, b530: `world direct not kept: none` 13312 per
256 frames, **52 atomics a frame through the body** (b528 on the same route: 29).

b531 records a whole pack draw (world box inside the guard band, or a local entry past its guard test) once: from a
forgotten state, `mesh_state`, UV scale, per-mesh mask/raster/light words and the template CALLs, then RET
(`static_pack_keep`); the model matrix `mesh_state` and the decode write is cut out, as `sl_keep` does, and
`p4_static_list_words` ([static_pack.h](../port/static_pack.h), host test in `tools/test_static_pack.py`) refuses
any address, jump, end, signal or matrix word and any CALL that is not to one of the packet's own templates. The list belongs to the atomic's `StaticList` entry (`pack` = the packet it calls into) and is
dropped with the pack binding, when the binding moves to another packet, and when its group is freed. Next frames:
model matrix (pack decode folded in) + BASE/CALL, and `wd_note`, so the field passes keep the entry as a direct one
and defer its emission like any static list. A direct emit touches the group, so a drawn group is never freed for
room. Instance memo is not used for pack lists (their box test is per atomic). The CPU-clip case (world box crossing
the guard band) keeps the per-mesh path.

Keys of a pack list: packet, geometry, normals, camera, render/Sky state and switch bits, materials, light, the
rasters it binds. Inputs that change three times within 8 frames of a recording send the entry the per-mesh way for
256 frames. An atomic drawn a second time in a state the pack refuses (battle: every frame) takes the plain path for
that draw; before, `sl_try` recorded a static list over it, whose `sl_drop` threw away the pack binding and the list
every frame (b530 battle: ~2000 pack rebinds per 256 frames).

PPSSPP results (counts only, b530 vs b531; routes desync, so per-window counts are of similar, not equal scenes):

| Route | b530 | b531 |
|---|---|---|
| margaret, `world direct not kept: none` per 256 frames, windows over the route | 4091 13699 5775 ... 10096 8310 ... 7686 | 1164 5277 3438 ... 6918 7822 ... 2048 |
| margaret, Heaven end, pack hits as one list CALL | none (no lists) | 768 of 768, 0 recordings, 0 refused |
| battle_b177, battle end, pack hits as list CALL | none | 1280 of 1280, 0 recordings |
| stress (9 warps, poisoned frees) | | no crash; no pack group freed in this run (group-free path not exercised) |

Screenshots: Heaven dialogue and battle render correctly. b530 itself desynced into battle results on the margaret
route (known drift, as b524-b528). PSP numbers: not yet taken (see Measurements).

## Migration order (by the task; each step a build, measured alone)

1. **Static world** — b531 (pack lists). Remaining body entries in the field passes, by the `world direct` log:
   `guard` (crossing the band: CPU clip, ~1.6 ms in b481), `fade` (material-alpha buckets, every frame), MatFX env.
2. **Dynamic rigid geometry** — moving frames already stay direct (`wd_moved`, b455); remaining: clumps drawn by
   command 9 / 4 outside the field passes (props, items). Same `WdEntry` scheme on `K_Clump_RenderAtomicIfVisibleCb`.
3. **Skinned characters** — the record exists (skin list); its cost is preparing bones (`geskin` 150k cycles a
   character, mostly data misses on `RwFrame`s). This is the flat bone array of [perf_status.md](perf_status.md)
   item 2, not a queue change.
4. **Particles and effects** — `fx_direct.h`/`ptank.h` build vertices every frame; deferral only helps their
   emission (small). Measure first.
5. **Transparent geometry** — order-dependent (late pass, `translucent_pass.h`); kept in game order, no sorting.
6. **Sprites, UI, text** — 2D evicts the icache for everything else (b447: without 2D -8.9 ms, -14k imiss). A
   per-draw record (4-vertex strip + state key, P3P style) emitted in one tight loop is the candidate; it is item 1
   of the perf plan.

Not planned: sorting or batching by state across the game's order. The passes' order carries alpha, stencil
(PS2 masks, DATE), depth and fade behaviour; equivalence would have to be shown per scene, and the b481 numbers
leave little for it to win.

## Media Engine readiness

The record (`WdEntry` + list) already has explicit inputs (matrix, list pointer, keys) and output (words appended to
the frame list); the emission loop (`wd_flush` -> `wd_emit_now`) reads no RenderWare structure except the state
cache and counters. Not changed for the ME in this work.

## Measurements

| Build | Where | Scene | Result |
|---|---|---|---|
| b481 `p4_world_defer` | PSP, profiled | Heaven standing | imiss 38.2k -> 36.6k, ~-0.4 ms CPU |
| b531 pack lists | PSP | pending | to take: b530 vs b531, Heaven standing (route of [perf_status.md](perf_status.md#how-to-work)), unprofiled `cpu_us` 3+ windows, then profiled `wpass`/`atomic`/imiss/dmiss |

Remaining field bodies at the margaret route's end (b531, PPSSPP): ~8 a frame `none`, ~7 `multi`; next step of
migration 1 is to name them (`world direct top` lines) before changing anything.
