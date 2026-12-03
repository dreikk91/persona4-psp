# mdlUpdateDrawState: character shadows and poses (b545 measurements)

`mdlUpdateDrawState` (decomp `Graphics/Model/mdlManager.c`, census FIXES hooks `p4_sec` 9-15) is each model's shadow
pass: it turns the light into a shear, poses the hierarchy for the shadow (sec 10 "dpose"), draws the model's
atomics through the shear (sec 13 "dvis": capsule shadows, `capsule_shadow`), and on a tick frameskip leaves undrawn
takes its no-shadow path ("dskip": `p4_shadow_skip_on`, b183). Hierarchy updates on undrawn ticks already return at
once (`func_00397c40`, `p4_frameskip_bones`).

## b545 diagnostics

- `p4_pose_census 1` (prof.h, with the clock profiler): every hierarchy update by who asked for it (advance, shadow
  pose, undrawn tick, rest of draw state, other), how many left the world matrices bit-identical, and how many were a
  second update of the same hierarchy in the same game tick.
- `p4_shadow_draw_off 1` (rwsky.c): sheared character shadows not drawn at all: the most the shadow drawing costs.

## PSP, b545, a random Heaven battle (profiler off unless said; per drawn frame)

| Arm | Frame |
|---|---|
| baseline (three windows) | 51.4-51.8 ms |
| `p4_shadow_draw_off 1` | 46.1-46.2 ms (**-5.5 ms**: the most capsule shadows can save) |
| `p4_shadow_skip_on 0` (b183's skip off) | 53.3-53.5 ms (the skip saves ~1.8 ms) |

Clock profiler, per drawn frame: `mdlUpdateDrawState` 3.46 M cycles (10.4 ms, 6 models): shadow drawing (dvis) 1.82 M
(5.5 ms), shadow pose (dpose) 0.62 M (1.9 ms), the rest (light, quaternions, colour scale, render states, attached
models) ~1 M (3 ms); its undrawn-tick path 0.5 M (1.5 ms). All hierarchy updates together (kmat, 20 a frame):
0.36 M (1.1 ms).

Pose census per drawn frame:

| Asked by | Updates | Matrices unchanged | Again in the same tick |
|---|---|---|---|
| shadow pose (drawn tick) | 4 | 0 | 0 |
| undrawn tick | 6.4 | 6.4 (return at once: `p4_frameskip_bones`) | 0.1 |
| rest of draw state (attached models) | 6 | 0 | 3.2 |
| other (model advance etc.) | 4.1 | 3.2 | 0 |

- The shadow pose is the drawn tick's real update (the undrawn ticks skipped theirs), not a repeat.
- 3.2 updates a frame give an identical pose (idle models), and 3.2 are a second update of an attached model in the
  same tick; with all hierarchy updates at ~1.1 ms a frame, removing those saves well under 1 ms.
- The cost is the shadow drawing itself: ~0.9 ms per character (capsules built from the bones every frame).

## b546: the capsule shadow pass broken down

`p4_capsule_stats 1` (b546, [shadow_capsules.h](../port/shadow_capsules.h)): system-clock timing of the sheared
shadow pass. PSP, b546, a random Heaven battle (5 characters with shadows), per drawn frame:

| Part | ms a frame | |
|---|---|---|
| whole shadow pass (shear on .. off) | 4.39 | clock profiler's dvis: 4.5 ms |
| capsule work per atomic (rig lookup, bone and shear transforms, append) | 1.51 | 60 atomics a frame (12 a character), 55 of them rigid pieces (accessories, weapons: one capsule each) |
| of it the rig lookups | 0.04 | rigs cached; 0 rebuilt |
| render (mask texture: states, RTT bind, striped clear, one fan per capsule; projected quad) | 1.69 | 5 draws, 264 capsules a frame |
| RenderWare's walk (mdlDrawVisibleAtomics) and our atomic entry | ~1.2 | the rest |

`p4_shadow_draw_off 1` in the same battle: 45.3-46.9 ms -> 40.9-42.9 ms (~3.5 ms).

Where it can go faster without changing the picture: the render's CPU side (8 state reads and toggles, a draw and 18
float vertices per capsule, the receiver's clip with its own view-projection, a texture sync per character); the 60
atomic visits a frame through RenderWare's walk for what is one capsule list per clump; the per-atomic matrix work (each
endpoint through the pose, the model and the shear separately, a square root per piece).

## b547-b552: capsule shadow pass made cheaper (PSP measurements)

All numbers: real PSP at 333 MHz, random Heaven battles reached from save 3 (`boot.sh`/`reboot.sh` in the session
scripts), profiler and hitch log off, switches poked between windows with `psp_probe_ab.py`, arms interleaved, steady
windows only (the first window of an arm spans the switch). CPU = `cpu_us` per drawn frame.

| Build | Switch (default) | What | Result |
|---|---|---|---|
| b547 | `p4_capsule_batch 1` | a character's fans in one vertex block, one VTYPE/BASE/VADDR, then a PRIM word a capsule | 43.0 vs 43.1 ms (6 shadows, 362 capsules): within noise; kept (fewer words, no syscall a capsule) |
| b548 | `p4_capsule_vfmt 1` | mask vertices without colour: float xyz, 12 bytes (AMC set to white: the mask's RGB is white as before, its alpha comes from the stencil REPLACE) | 45.57 vs 46.14 ms (7 shadows, 388 capsules): **-0.55 ms**; 36.22 vs 36.49 ms (270 capsules) |
| b548 | `p4_capsule_mshear` (removed) | a local-space body's model x shear premultiplied once per atomic | 46.07 vs 46.14 ms: no gain (the per-piece work is memory-bound) |
| b549 | `p4_capsule_vfmt 2` (removed) | s16 positions in 3D mode (6 bytes a vertex, 1/128 px) | 36.24 vs 36.22 ms: no gain over 1 |
| b550 | `p4_capsule_vfmt 3` (removed) | prepared fans by GE morphing: 32 prepared arcs x 3 s16 targets; a capsule = 8 list words (VADDR, translation, weights r, ex, ez, PRIM) | 49.28 vs 49.42 ms, then 49.285 vs 49.28 ms: no gain. The fill's cost is the per-vertex arc test both paths share, not stores or bytes |
| b551 | `p4_capsule_rigid_cache 1` | rigid-piece bounds in a 256-entry table hashed by geometry; the b197 cache held 32 round-robin | tank Shadow battle (EM08D + EM04A, 73 rigid pieces a frame): 49.38 vs **51.02 ms (-1.64 ms)**; shadows then cost 3.4 ms instead of 5.1 |

Picture checks: `p4_anim_freeze 1` poked by hand (the probe restores only the switches it sets), screenshots with
each format alternated; the Heaven floor's animated static makes most pairs differ everywhere, so pairs whose static
happened to match were compared. Same-format pairs: 0-145 pixels over 8 levels; vfmt 0/1/2/3 cross pairs: 13-169, at
the same places (scattered, no shadow-shaped area). Shadows-off shots show the shadow areas the others share.
Never `savemem` VRAM for this: it froze the game (2026-11-29); the probe's `--shot` copies the frame to RAM first.

b552 breakdown (`p4_capsule_stats 1`, 7 shadows, 356 capsules, per frame): pass 2.44 ms = capsule work 0.65 + render
1.27 (fans 0.68) + RenderWare walk and our atomic entry ~0.52; rigid bounds rebuilt 0.

Step 3 of the plan (bypass `mdlDrawVisibleAtomics` with prepared per-character lists) is not built: its ceiling is the
~0.5 ms walk, and most of that is `RpAtomicGetWorldBoundingSphere` (frame LTM) and the frustum test, which a
prepared list must still do to keep the same culling. Not worth its risk before the items below.

## b552 battle frame, clock profiler (ranking only: profiled cycles)

`p4_prof_clock 1`, 7 shadows, frame 17.9 M cycles. Largest: world passes `wpass` 5.74 M (of it `wemit` 3.29 M in 29
calls: the arena's world packets, with guard clipping `gclip` 1.68 M in 91 calls), `atomic` 4.1 M, `dstate` 2.82 M
(shadow drawing `dvis` 1.16 M, shadow pose `dpose` 0.64 M), 2D 1.62 M, animation `qmodel` 1.52 M + `aadv` 1.38 M,
`geskin` 1.33 M. **Next target: the battle arena's world-packet emission (`wemit`/`gclip`, ~5 M cycles)**: see
[guard_offline.md](guard_offline.md) b543-b544; the crossing runs that still decode and cut on the CPU, and the
safe-triangle stretches, are the candidates (offline cut packets per run, so no run needs a CPU decode).

## b557: is the capsule shadow pass the only character shadow in battle?

The user saw 15 -> 20 FPS with `p4_shadow_draw_off 1` and no change in the picture. Checked on the PSP (tank battle,
arena F240, frozen animation, screenshots 0/1/0/1/0, pairs with the same floor-noise phase compared):

- Yes: render-to-texture passes equal capsule draws (1,280 per 256 frames) and no shadow-camera atomics are drawn in
  battle (`rtt ... atomics 0`); nothing is drawn twice and no old mask stays on screen.
- The shadows are visible: shots 0 vs 1 with the same noise phase differ in 2,528-2,531 pixels, all on the floor beside
  the tank and under the hero (the soft capsule shadows); same-setting pairs differ only in the UI ring.
- 15 -> 20 FPS is frameskip quantisation (66.7 / 50 / 33.3 ms frames): the pass's 3.4-5.5 ms moves frames across 50 ms.
  On Heaven's bright noisy floor the soft shadows are easy to miss. They stay on.

## b562-b563: model silhouettes instead of capsules (Crisis Core style), first PSP results

`p4_shadow_silhouette 1` (off by default, capsules stay the fallback): during the sheared pass each skinned atomic writes a
block into the frame list: its model matrix (the shear), its bone palette (BONE words, slots reused as the body path
does), then per weight group only VTYPE/BASE/VADDR/IADDR/PRIM (no texture, material, lighting, colour or MatFX words).
The vertex data is the body's prepared GE batches (`skin_geometry`, found without building). At the pass's end the
mask is bound as before, a view matrix maps world x z onto it, and the GE skins and flattens each block into the
stencil mask; rigid pieces keep their capsules in the same mask. The floor projection, its alpha and the untouched scene
stencil/depth are unchanged. Diagnostics: `p4_shadow_silhouette 2` builds the blocks without drawing them;
`p4_capsule_show_mask 1` draws the last mask of the frame at the screen's top left.

PSP, tank battle (arena F240; 4 party silhouettes, the tank's 55 rigid pieces as capsules), interleaved, per tick:

| Mode | CPU ms | vs capsules |
|---|---|---|
| capsules | 47.0 | |
| silhouette blocks built, not drawn | 47.9 | +0.9 (CPU: bone palette, ~85 bone matrices folded and written per atomic, cache search) |
| silhouettes drawn | 49.3 | +2.3 (the GE skinning the full bodies again: GE wait stays ~47 us, so the CPU loses it to the shared bus) |

On-screen FPS: 20.3-21.6 (silhouettes) vs 20.3-22.0 (capsules). Display list: ~4,800 words (19 KB) a frame, no
persistent memory. Pictures: the mask holds the real outline (legs, arms, head) where capsules give blobs
(`docs/img_b563_shadow_masks.png`, left silhouette, right capsules); in the frame the shadows sit where the capsule
shadows were (434 pixels differ, all at the characters' feet).

Why Crisis Core's is cheap and ours is not yet: its skinned vertices carry 1.7 weight slots on average (ours 8, b360
ge_frame.md), and it draws the model's own lists again; our second skinning pass costs the GE a whole body each.
Candidates: a shadow-only vertex copy (s16 position + 1-2 weights, ~8 bytes) built once per geometry, the existing
simplified shadow LOD of the field camera (`p4_shadow_lod`, b403: 40 % of the triangles, fewer bones), and the bone
palette shared with the body's skin list in the same frame.

## b566-b567: capsule arithmetic, the walk, a shadow mesh (PPSSPP checks; PSP A/B pending)

Which capsule operations used the VFPU before b567: none. The compiled capsule code (`capsule_shadow_body`,
`capsule_shadow_rigid`, `capsule_render`, `capsule_scale`) had 0 VFPU and ~1,000 scalar FPU instructions.

| Build | Switch (default) | What | Checked (PPSSPP) |
|---|---|---|---|
| b566 | `p4_capsule_arc 1` | the fan's arc found once per capsule (nearest of 16 directions by 4 compares, the two boundary rim vertices by the original test); the rim written without a branch (19 instructions a vertex, no FPU compare-and-branch) | same decisions: host test 10^6 directions 0 differing; in game 5.1 M decisions 0 differing (`p4_capsule_arc_check`) |
| b567 | `p4_capsule_vfpu 1` | a piece in one VFPU block: M = pose x S (S = shear, or model x shear once per atomic), both endpoints `vtfm4` through M, scale by `vdot`/`vmax`/`vsqrt`; rigid pieces: model x shear and both ends; sanity by the bits | 73,959 pieces a window, 0 unaligned; largest endpoint difference 0.00018 world units (~10^-4 mask pixel), radius 0.000015 (`p4_capsule_vfpu_check`) |
| b567 | `p4_shadow_silhouette 3` (experiment, off) | a shadow mesh per skinned geometry, built once: each vertex's dominant bone, bones with under 1 % of the vertices folded into the nearest kept ancestor (24 kept at most), triangles grouped by kept bone (a triangle spanning groups in each), s16 positions in bone space; a group = one MODEL matrix and a PRIM, no GE skinning | 4 party members: 22-24 of 73-105 bones kept, 2,148-3,274 triangles, 39-59 KB each (136 KB); the mask shows outlines with limbs where capsules give blobs, thinner than the capsules (their radius is x1.12) |

The walk (`mdlDrawAtomicIfVisible`, census C): per atomic a flag test, `RpAtomicGetWorldBoundingSphere` (the frame's LTM)
and `RwCameraFrustumTestSphere`, then the render callback, which is the port's own `func_003be9f0`: no RenderWare
pipeline sits between the walk and `capsule_shadow`. A prepared per-character list can only drop the callback hops; the
sphere and frustum test must stay or the culling changes (PPSSPP: 281 of 7,936 atomics a window fail it). With
`p4_capsule_stats 1` the profiling build times both (linker wraps): PPSSPP 0.065 + 0.03 ms a frame of a 1.45 ms pass.
The PSP split decides whether a descriptor is worth building.

PSP A/B: `sh tools/psp_shadow_ab.sh 3` in a battle with the b567 PSPLink session (arms base, arc0, vfpu0, scalar,
sil1, sil3 interleaved; a stats arm; mask screenshots of modes 0, 1, 3).
