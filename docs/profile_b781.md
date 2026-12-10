# Where the frame goes, b781 (PSP 333 MHz, profiled, 2026-12-07, s783)

Profiled (`profmode t`) cycles per frame (k = thousand cycles; profiled frames are slower than unprofiled, compare only
within this table). Defaults of b781: lighting + MatFX on, `p4_env_lit_list` 2. Every window `mhz=333 resets=0`.
Logs: `build/psplink_b781/experiments/s783_*.log`.

| scene | frame | mainDraw (self) | linkOt | SKIP linkOt | other large | memory stall |
|---|---|---|---|---|---|---|
| Heaven moving (side_lr) | 17.2 M | 10.0 M (4.2) | 2.9 M | 0.76 M | collision controller 0.58 + 0.51 (skip) | 56% |
| entrance moving | 22.8 M (2 ticks) | 10.8 M (3.8) | 3.5 M | **3.3 M** | shadow map camera 0.95 M | ~55% |
| Junes 9/4 standing | 14.6 M | 6.2 M (3.3) | 1.3 M | 0.2 M | **shadow map camera 4.9 M** (self 1.3) | ~55% |
| tank battle 578, light on | 14.6 M | 11.8 M (5.8) | 1.0 M | 0.2 M | OT 0x1c draw state 2.6 M, world pass 2.2 M, 0x109 1.3 M | 58% |
| tank battle 578, light off | 14.5 M | 11.7 M (5.8) | 1.0 M | 0.2 M | | |

Findings:

- **Lighting now costs ~0.14 M cycles a frame in the tank battle** (on 14.63 M, off 14.49 M, 30 s settle per arm): with
  the GE-lit env pass the lit skinned party is cheap (geskin + sbones + sdraw ~0.5 M in all, lit or not). The
  skinned-lighting item has little left to win here.
- **Entrance: the skipped tick pays the whole scene update** (`SKIP draw scene(linkOt)` 3.3 M against 3.5 M drawn):
  `mdlAdvanceModel` for the entrance's NPCs runs on a tick nobody sees. Heaven's skipped linkOt is 0.76 M. Largest
  single CPU item in a moving field: candidate for animation advanced once per two ticks (time x 2) for models with
  no game-visible side effect, with a check mode.
- **Junes: the shadow map camera task is 4.9 M cycles** (Heaven 0.15 M): it probably holds the world pass (OT key 5, 4.2 M
  inclusive, `wpass` 5.2 M) in that field. Junes was GE-bound before (GE wait); check which camera draws the town.
- Memory stall is 55-58% of every frame and the instruction misses 40-56 k a frame: code size and data locality
  matter more than arithmetic (P3P/AwSDK-style compact passes, fewer code paths per atomic).

## Original geometry buffers (task 3, code census)

Port readers of RenderWare's static arrays (grep of `port/`): positions `morphTarget->verts` in rwsky.c, static_list.h,
collision.h, far_lod.h, shadow_capsules.h, static_pack_runtime.h, env_list.h; triangles only in collision.h, mesh.h,
meshkit.h; UVs and prelight in rwsky.c, static_list.h, far_lod.h, static_pack_runtime.h, env_list.h; mesh index lists
(`firstMeshOffset`) in the render paths, far_lod.h and list_hunt.h. Plus the retail code itself (collision builds,
geometry locks for UV scroll / vertex animation: the `locked` / `changed` misses of the static lists).

What can go without touching game semantics, for geometry the pack holds whole (not locked since load, no alpha-test
refusal): UVs, prelight colours and normals (renderer-only), the mesh index lists once every path draws from the pack
(fallback: reload from the disc file on a miss). Positions and triangles stay (collision, picking, destruction).
At Junes the RW arrays are 840 KB (memory audit b585): roughly 40-50% of them are UV/colour/normal/index data.
Not started: needs a "never locked" proof per geometry (lock hook in the retail `RpGeometryLock` wrapper) and a
fallback that re-reads the arrays before any lock.

## s784-s785 follow-up (b781 profiled, b785 A/B, 333 MHz)

s784 (profiled, `profmode t`): what the two largest items are made of.

| Scene / arm | Frame (profiled ms) | Item |
|---|---|---|
| Entrance moving, default | 79.6 | SKIP linkOt 3.43 M, drawn linkOt 3.43 M; alayer 3.5 M (45 calls), apose 2.3 M (19), aadv 5.6 M |
| Entrance, `p4_anim_freeze=2` (no bone matrices, upper bound) | 69.1 | -10.5 ms profiled |
| Junes standing, default | 51.7 | shadow map camera 4.88 M (self 1.27 M) |
| Junes, `p4_shadow_props=0` | 46.5 | shadow map camera 4.08 M |
| Junes, `p4_shadow_lod=1` | 49.9 | shadow map camera 4.99 M (no gain) |

The Junes shadow camera is mostly the two characters drawn into their 128x128 camera textures every frame (props
~0.8 M, triangle LOD nothing). The camera textures keep their own VRAM slot between frames, so a silhouette can be
reused while the camera keeps following the caster.

s785 (unprofiled, A/B/A/B, b785):

| Arms | Frame ms | CPU ms | Counters |
|---|---|---|---|
| Junes 9/4 `p4_shadow_reuse` 0 / 1 / 0 / 1 | 45.58 / 42.83 / 45.11 / 43.02 | 42.79 / 39.01 / 42.19 / 38.88 | rtt clears 512 -> 256, atomics 3072 -> 1536 per 256 frames |
| Entrance floor 1 moving `p4_look_skip` 0 / 1 / 0 / 1 | 63.21 / 62.68 / 62.40 / 62.06 | 62.91 / 62.40 / 62.01 / 61.73 | 159-229 look-at calls skipped per 256 frames |

- `p4_shadow_reuse` 1 saves ~3.5 ms CPU at Junes (frame -2.4 ms: GE wait rises to ~4 ms). Standing screenshots with
  0 and 1 match. Off until checked in motion (the silhouette pose lags one drawn frame; position does not).
  The entrance also has 2 shadow passes a frame (rtt passes 512 per 256 frames): not measured with reuse.
- `p4_look_skip` is neutral: under one look-at call a frame falls in an undrawn tick, so the entrance's undrawn-tick
  cost is not the look-at pose. Stays off.
- The entrance's SKIP linkOt (3.4 M) is still the largest moving-field item; next step there is a per-model census of
  the undrawn tick (`p4_model_census`) before choosing what to advance less often.

## b786 `p4_pose_lazy` (s788, entrance floor 1 moving, profiled t, A/B/A/B)

Hot-function review (existing s784/s787 profiles): the hot anim paths are decomp/port C, not translated code, and exact
rewrites (VFPU multiply, AddAnimTime, the Izanagi batch) were neutral. `mdlUpdateHierarchyPose` was 2.3 M cycles a
frame with 60% memory stall: it wrote every bone frame (modelling, LTM, flags). `p4_pose_lazy` 1 marks them lazy as
the plain update does (LOCALSPACE hierarchies keep their base matrix per slot).

| Arms | Frame ms | CPU ms | Lazy counters per 256 frames |
|---|---|---|---|
| `p4_pose_lazy` 0 / 1 / 0 / 1 | 62.80 / 61.61 / 63.36 / 62.36 | 62.58 / 61.39 / 63.03 / 62.06 | deferred 26.9k -> 203-313k; written on read: objects 3.1k -> 11-16k, child 0 -> 1.9-3.1k; lost 0 |

- About -1.1 ms (profiled) in both pairs; lost 0, no crash; standing screenshots with 0 and 1 show normal poses.
- Readers still pull ~5% of the deferred frames (objects on bones, child frames), so part of the saving goes back.
- Off until an unprofiled run and a motion check (Junes, tank battle).

## s789: shadow camera split (Junes) and battle shadow modes (b786, profiled t, one boot)

After the FlatOut: Head On study (its car and driver shadows: one 128x128 texture per caster, a flat-grey draw of a
proxy mesh, projected onto the ground triangles under it), the question was whether P4's shadow passes are bound by
vertices.

Junes 9/4 standing, shadow camera task (cycles per drawn frame):

| Arm | Frame ms | CPU ms | Overlay FPS | Shadow camera cpu_k | self_k |
|---|---|---|---|---|---|
| default | 35.73 | 34.62 | 26-27.5 | 4,604 | 1,155 |
| `p4_shadow_reuse` 1 | 34.79 | 32.08 | 28.5-29.5 | 3,437 | 765 |
| default | 35.86 | 34.72 | 28-29 | 4,604 | 1,164 |

- Redrawing the silhouettes is ~2.3 M of the 4.6 M (twice the reuse saving); the rest (~2.3 M) is per-frame camera
  work that reuse does not touch (self ~0.8 M of it).
- The sections that fall with reuse are per-model setup: `qmodel` -282k, `asl` -257k, `mesh` -194k, `sbones` -142k,
  `msetup` -72k, plus animation sections (`aadv`, `alayer`, `kmat`) through fewer cache misses. Vertex sections do not
  move: fewer triangles cannot help (as `p4_shadow_lod` showed in s784). The target is per-model work, not geometry.

Tank battle 578 (command menu idle), one arm each, screenshot after each arm (`docs/img_s789_battle_shadows.png`,
left to right: capsules / PS2 / shadow mesh; different animation moments):

| Arm | Frame ms | CPU ms | Overlay FPS | Look |
|---|---|---|---|---|
| capsules (default) | 33.75 | 29.34 | 30 | soft blobs; gaps between pieces in motion (user) |
| `p4_shadow_capsule` 0 (original PS2 projected model) | 43.32 | 43.07 | 23-30 | sharp real outline, as the weapons already have |
| `p4_shadow_silhouette` 3 (shadow mesh per geometry, built once) | 33.89 | 30.92 | 28.5-30 | outline with limbs, same mask alpha as capsules |

- The PS2 shadows cost +13.7 ms CPU: each caster drawn again through the full model path (per-model work, as above).
- The shadow mesh (FlatOut's `body_shadow` idea, generated) keeps the frame (+1.6 ms CPU profiled, one sample;
  s569 unprofiled had -0.32 ms) and has no gaps between pieces. Candidate to replace capsules; needs a motion check
  and the user's look approval (it is as faint as the capsules: the mask alpha could be raised toward the PS2 look).

## s790 (b787, profiled, 2026-12-08): `p4_shadow_direct`, battle shadows from built meshes

`p4_shadow_direct` 1 (`port/shadow_capsules.h`, census FIXES in `mdlUpdateDrawState`): every piece of a character's
battle shadow comes from a mesh built once per geometry. Skinned pieces use the `sil3` shadow mesh; rigid pieces
(weapons, accessories, the tank's parts) are one s16 group each, drawn with one MODEL matrix (Q x model x shear).
Weapons join their owner's sheared pass. Before, they were drawn after it with a sheared copy of their frame and a
second full RenderWare draw, which is why they kept the PS2 shadow. All groups are written into the frame's display
list after a `list_room(LK_SHADOW)` check; no persistent list. Meshes are keyed by geometry (shared by identical enemies); a
geometry at a freed one's address is rebuilt when its vertex pointer, count or sampled contents differ (issue #24).

Tank battle 578 (command menu idle), one boot, three samples per arm (`docs/img_s790_battle_shadows.png`, left to
right: capsules / `sil3` / direct):

| Arm | Frame ms | CPU ms | GE wait ms | Overlay FPS | Shadow pieces / frame |
|---|---|---|---|---|---|
| capsules | 33.79 | 29.47 | 0.08 | 30 30 27 | 55 rigid capsules + rigs; weapons PS2 |
| `p4_shadow_silhouette` 3 | 33.82 | 30.66 | 3.01 | 30 30 30 | 4.5 skinned meshes; rigid capsules; weapons PS2 |
| `p4_shadow_direct` 1 | 33.69 | 29.41 | 4.16 | 28.5 30 29.5 | 64 pieces, all meshes (64 built, 241 KB), 0 fallbacks |
| capsules | 33.69 | 29.54 | 0.13 | 30 30 30 | as the first arm |

- Direct costs no CPU against capsules (29.41 vs 29.47 / 29.54 ms) and is 1.2 ms under `sil3`. It draws every piece
  exactly, weapons included, which removed their second full draw.
- About 2,750 list words a frame in the shadow pass (704,000 per 256 frames).
- GE wait rises (0.1 -> 4.2 ms) without moving the frame: the GE fills the time the CPU no longer spends.
- PPSSPP stress (`tools/psp_stress.py build/psplink_b787 --warps 3 --battle 578 --set p4_shadow_direct=1`, poisoned
  frees): three field changes, Junes, battle 578; no crash or invalid address, 73 meshes built, 0 fallbacks.
- Look approval pending (the shadows are as faint as before; the mask alpha is unchanged).

## s793 (b793, profiled, 2026-12-08): `p4_shadow_field_direct`, field shadow cameras from the shadow meshes

`p4_shadow_field_direct` 1 (`port/shadow_capsules.h`, census FIXES in `FldShadow_CasterStep`): each field shadow caster
is one queue node that draws the battle shadow meshes flat into the camera texture that `FldShadow_UpdateSceneShadow`
/ `UpdateModelShadow` bound, in place of `mdlQueueModelForDraw` and RenderWare's walk. Model casters advance their
animation in this code; weapon children take the parent's colour (and the game's "uncoloured" flag), and clone layer
effects still go to the owner's queue. Anything else (model effects, nested weapons, see-through colour, ptank/morph,
no mesh) keeps the game's path.

Junes 9/4 standing, one session, three samples per arm (`BOOT=nr`):

| Arm | Frame ms | CPU ms | GE wait ms | Overlay FPS |
|---|---|---|---|---|
| off | 33.62 | 28.39 | 5.16 | 30 30 30 |
| `p4_shadow_field_direct` 1 | 33.36 | 21.79 | 11.48 | 30 29 30 |

- CPU -6.6 ms. PPSSPP (same scene): RenderWare atomics into camera textures 12 -> 0 a frame, 12 direct, 0 fallbacks,
  78 KB of meshes (25 built).
- `p4_shot_rtt` shots: the camera texture's lit part (fade strips over the silhouette's stencil) matches. Only the
  unlit upper body differs: RGB 8/255 on the game's path, 0 direct (below anything the shadow shows).
- The earlier s791 (b791) only covered scene casters partly: one caster's weapon child sent the whole model back to
  RenderWare (33.7 -> 30.8 ms).

Tank battle 578, same session (`d2`, `p4_shadow_ps2_alpha` 1, timed out before its window):

| Arm | Frame ms | CPU ms | GE wait ms | Overlay FPS |
|---|---|---|---|---|
| PS2 (`p4_shadow_capsule` 0) | 33.66 | 32.17 | 1.42 | 30 29.5 30 |
| direct, `p4_shadow_ps2_alpha` 0 | 33.62 | 27.95 | 5.61 | 29 30 30 |
