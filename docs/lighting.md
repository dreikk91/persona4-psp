# Lighting: what the PS2 does and what the port does (b633-b636)

Issues: [#4](https://github.com/dreikk91/persona4-psp/issues/4) (characters too bright),
[#32](https://github.com/dreikk91/persona4-psp/issues/32) (umbrella canopy nearly opaque).
Switches: [runtime_controls.md](runtime_controls.md) (`p4_light_world`, `p4_light_char`, `p4_cull_char`, diagnostic
`p4_probe_light`).

## Status

| What | Switch | Default | Checked |
|---|---|---|---|
| Lights from the world being rendered (ambient + two directionals, light C in battles) | `p4_light_world` | 1 (b777) | PPSSPP: the light sets of each pass logged (below) |
| Textured lit geometry without prelight (flags 0x77: characters, held props, the umbrella canopy) lit on the GE | `p4_light_char` | 1 (b777) | PPSSPP: 4/12 kitchen and rain street against the PS2 (issue #32's picture) |
| Its MatFX env pass coloured by the light | follows `p4_light_char` | | PPSSPP |
| Back faces of that class culled when RenderWare asks (no face spots) | `p4_cull_char` | -1: follows `p4_light_char` | PPSSPP: 4/12 classroom, farmland (issue #4's picture), rain street |
| Lit GE-skinned characters keep the GE env pass (TV glasses in battle) | `p4_matfx_env_ge_lit` | 1 (only acts with `p4_light_char`) | PPSSPP: tank battle 578, counters |
| GE env pass drawn from the weight groups when the batch's original was freed | `p4_matfx_env_grp` | -1: follows `p4_light_char` | PPSSPP: tank battle 578, counters |
| Prelight inside lit pipelines not doubled | none yet | | measured on the PS2 only (below) |

Both switches stay off until a PSP session measures them (frame time, GE, CPU, memory). With both on, the port
reproduces the PS2's light equation for unprelit lit geometry exactly (checked against a GS dump, below).

## How the PS2 lights an atomic

**The light rig.** `kwlnInitSceneRig` (FUN_00456e40) creates one world (gp ba70) with three lights, read by
`K_Clump_GetLightA/B/C` (gp ba74, ba78, ba7c): A ambient, B directional (flags 3), C directional (flags 1, atomics only).
`tools/ps2_state_lights.py state.p2s` prints them from a PCSX2 savestate: between frames all three are in the main world;
fields A 0.6 grey, B 0.4 along +Z, C 0.6; battle states A (0.9, 0.7, 1.0), C (1.0, 0.8, 1.0).

**Which lights an atomic gets.** RenderWare lights an atomic with the global lights (`directionalLightList`, RpWorld
+0x3c) of `RWSRCGLOBAL(curWorld)` (RwGlobals + 4, 0x8872e4), the world of the camera being updated, that have
`rpLIGHTLIGHTATOMICS`. The game changes that set while it draws:

- Fields: `resrcMngRenderCameraFade` (FUN_00147910) detaches C and loads A and B from the field's environment resource
  (colour, target colour, light transform); `resrcMngRenderCamera` restores them. `FldResource_BeginDrawState` moves A and
  B into the field's own world and the camera with them.
- Events (`y_fclModel.c`), battle panels and effects set A, B or C for their own passes.

PPSSPP b633 (`p4_probe_light`, Heaven then 4/12 morning) logged 14 different light sets, several of them inside one
frame, e.g. the kitchen's characters under A (0.70, 0.70, 0.65) + B (1.0) along (-0.65, -0.71, -0.27), the main world's
A 0.6 + C 0.6 + B 0.4 in other passes. b632's `scene_lights` read A and B by their globals whatever world held them
and never C.

**The equation**, unprelit lit geometry (rpGEOMETRYLIGHT, no rpGEOMETRYPRELIT), material colour `mc`, surface
properties `ka`, `kd`:

    GS RGB   = min(1, ka x ambient + kd x sum over directionals of colour x max(0, -N . at)) x mc x 128
    GS alpha = mc.alpha x 128 / 255

**Evidence**: PCSX2 savestate `ss_tri.p2s` (Dojima's living room, 4/17) and the GS dump of the same moment
(`snaps/...20261125212732.gs.zst`, `tools/gs_colours.py FILE 2`). The hero's and Nanako's draws (groups 48-62) span
RGB (0x41, 0x3a, 0x35) to (0x80, 0x80, 0x80). Their materials (EE memory) are white with ka = kd = 0.7; the field's
environment resource holds ambient (0.73, 0.65, 0.60) and a white directional light along (0.707, -0.707, 0):

- shadowed side: 0.73 x 0.7 x 128 = 65.4 -> 0x41; 0.65 x 0.7 x 128 = 58.2 -> 0x3a; 0.60 x 0.7 x 128 = 53.8 -> 0x35;
- lit side: 0.511 + 0.7 > 1, clamped: 0x80.

On the GE (255 = 1.0, texture x colour) that is plain hardware lighting: emissive = mc x ka x ambient, light i diffuse =
mc x kd x colour i, CMAT ambient = the vertex colour (black without prelight). `bind_ge_light` already did this for light
0; b633 adds light 1.

**Clamp order.** The PS2 clamps the light sum before it multiplies by the material colour: the room's prelit + lit
geometry (material 0xb4b4b4) peaks at 0x5a = 0x80 x 0xb4 / 255 in the dump. The GE folds `mc` into the light colours and
clamps after, so a tinted material that saturates comes out brighter than on the PS2. Characters' materials are white:
no difference there.

**Prelight in a lit pipeline.** The room's prelit alpha is 0xff in EE memory and 0x80 in the GS stream, so the lit
pipeline converts prelight as P / 255 x 128 (1.0 = 0x80), not as the raw GS colour. In GE units that is the prelight
unchanged. The port doubles prelight everywhere (`double_colour`: right for unlit prelit geometry, where the GS gets the
byte as it is), so prelit + lit surfaces (flags 0x7f: most of a room) get up to twice the PS2's prelight under the
light. Not changed yet: it touches the mesh cache, static lists, the static pack and skin streams, and the room's own
light set (ambient (0.29, 0.40, 0.80)-like in the dump, under the event's lights) has to be logged first.

**MatFX env pass.** In the dump both passes of an env-mapped mesh carry the same RGBAQ (groups 19/20, 21/22, 66/67): the
env pass takes the lit colour, scaled by the coefficient. b632 used white x material x coefficient for unprelit meshes.

## Face spots (b633 with `p4_light_char`, fixed in b634)

With b633's `p4_light_char` 1 the characters' faces showed grey and dark patches with sharp edges (Chie, Yukiko, 4/12
classroom and farmland; PPSSPP, also reported with screenshots). What it was not, each checked in the farmland
dialogue by switching at run time (`build/light/b633_face`): the GE skin streams (`p4_ge_skin` 0, CPU skinning and
lighting: same patches), the weight groups (`p4_skin_wsplit` 0), the dropped vertex colour (`p4_skin_nocolour` 0); the
normals are all unit length (`p4_probe_light` 3/4 dumps the face, eye, mouth and hair vertices).

What it was: the skin is double-sided by duplicated triangles. In Chie's `bc003_face_t01` mesh (every bit of skin, not
only the face) 205 positions carry two vertices whose normals point opposite ways (177 degrees apart). A model built
like that relies on back faces being culled: RenderWare's cull mode is back (render state 20 == 2) for these draws,
but the port culled only lit untextured meshes (`p4_cull_back` 3, b382; culling everything, mode 1, made holes in walls
and curtains in b505). Unlit, both layers look the same and nothing showed. Lit, the inner layer is shaded as seen
from behind and wins the depth test in patches. `p4_cull_back` 1 in the classroom made the faces even at once
(`build/light/b633_cull`).

b634 `p4_cull_char`: mode 3 / 4 also culls the 0x77 class (textured, lit, no prelight) when RenderWare asks; -1 (the
default) follows `p4_light_char`, so b632's drawing is unchanged with both off. With it the faces are even, the eyes and
mouths stay, hair and backs (characters walking away, the crowd at the 4/12 crime scene) show no holes
(`build/light/b634_on`, `b634_cull`). The umbrella canopy is the same class: with culling one layer of it is drawn
instead of two, lighter, the head and ribs showing through as on the PS2 (`build/light/b634_street/shot_130.5.png`).
An atomic that culls is drawn on its own rather than in an instance batch (`ib_take`), as for the b382 class.

**White floor triangles in the tank battle (b635, fixed in b636).** With `p4_light_char` 1 the arena's far floor lost
its fog in a white and dark triangle checker (user's screenshot). From boot: `p4_light_char` alone gave it,
`p4_light_world` alone did not, `p4_cull_char` 0 removed it, the env switches did not matter
(`build/light/b635_floor_*`). Cause: `cull_atomic_flags` (the class `bind_depth` culls by) was set per atomic and
never cleared, so the Im3D, particle-tank and cloud draws after a character were culled as if they were that
character: every other triangle of the arena's fog (RenderWare cull mode back, strip winding) went. The same leak
existed for the b382 class (lit untextured), rarely hit. b636 clears it before those draws (`im2d.h`, `ptank.h`,
`cloud.h`): the fogged floor is back with both switches on (`build/light/b636_floor`), the faces stay even
(`build/light/b636_class`).

## The umbrella (issue #32)

`p4_probe_light` on the 4/12 rain street: the clear umbrella is three geometries, all flags 0x77 (lit, no prelight):
the frame (535 vertices, `kasa_toumei`, material white, opaque) and two canopy halves (18 vertices each, material
0x73ffffff, ka = kd = 0.7, MatFX env coefficient 0.100, `kasa_env`, TEST 0x735fb: GEQUAL 0x5f, RGB_ONLY on failure).

- Alpha: PS2 vertex alpha 0x73 x 128 / 255 = 0x39, the value in the PS2 dump of 2026-11-15
  ([alpha_rendering.md](alpha_rendering.md#ps2-reference-pcsx2-gs-dump-2026-11-15)). The port's alpha is 0x73 / 255 = 0.45 of
  opaque, the same weight. Alpha was never the problem.
- Colour: b632 drew the canopy unlit, full white; the PS2 lights it (shadowed side 0.49 x the ambient). Most of the
  "opaque white" was the missing light. With `p4_light_char` 1 the canopy turns grey and the hero's head and the ribs show
  through it as in issue #32's PS2 picture (PPSSPP b633, `build/light/b633_ab2/shot_135.5.png` against
  `build/light/b632_0412am/shot_135.5.png`).
- Env pass: coloured by the light (x 0.1) through the CPU pass (`env_light`): a lit env pass skips the recorded env list,
  whose colours are baked (36 vertices an umbrella; `lit env vertices` in the `matfx env` log line).
- Sides: the two 18-vertex halves are the outer and inner surfaces. b633 drew both from everywhere (two layers of 0.45);
  b634 with `p4_cull_char` draws the one facing the camera, as RenderWare's back-face culling does.

## Port implementation (b633)

- `SceneLight` holds the ambient and two directional lights. GE lights 0 and 1; 2 and 3 stay free because `env_list.h`
  generates its texture coordinates from their positions. A third directional light would be counted in
  `directionals over 2 dropped` (the `light world` log line): 0 in every run so far.
- `scene_lights` with `p4_light_world` 1 walks the current world's light list; without a world being rendered it falls back
  to the globals (`none` in the log line). World sectors stay unlit, as before.
- `p4_light_char` passes the geometry's normals, so every path draws it lit: GE skinning (`draw_skinned_ge` lit streams,
  +4 bytes a vertex for the s8 normal, a separate skin cache key), static lists, instance batches and far proxies (their keys
  hash the light). The static list key also carries both switches.
- A lit skinned character with a MatFX env map left the GE env pass in b633/b634 (`p4_matfx_env_ge` needed an unlit
  stream) and was skinned on the CPU (`p4_matfx_env_skin`). b635 keeps it on the GE: see "Battles" below.
- .bss was full: b633 moved `dma_sink` (16 KB) into the image's VU block (`vu_place.h`).

## To measure on the PSP

Same boot, profiling build, 333 MHz, `p4_vram_*` (eDRAM) off: Dojima's kitchen 4/12 morning, the 4/12 rain street, the
4/12 after-school field (issue #4's picture), Heaven, a battle, with `p4_light_world` 1 + `p4_light_char` 1 against
both 0: `hwperf` frame / CPU / GE wait, `skin` lines (lit streams are 4 bytes a vertex larger), `matfx env` lit counts,
memory (`p4_memstat`), and the faces (no spots) and the umbrella from above and below; in the tank battle
`p4_matfx_env_ge_lit` 1 against 0 (`skin cpu ... env` and the frame time). `p4_cull_char` follows
`p4_light_char`; culling halves the character triangles the GE fills, but culled props leave instance batches.
PPSSPP numbers are not performance results.

## Battles (b635, PPSSPP)

Route: f63 (Heaven), then scene requests field 9 room 4 (Junes) at 60 s and battle 578 (the tank, arena F240) at 85 s
(`p4_scene_req`; a request sent before about 50 s, while Heaven loads, is lost). `build/light/b634_battle`,
`b635_bat_*`, `b635_intro_*`, `b635_bat_off`.

- **Lights.** `p4_probe_light` logged 15 light sets in the battle; many carry a second directional light (light C, e.g.
  (0.84, 0.78, 0.86) next to B (0.98, 0.98, 0.96)), which `p4_light_world` takes. `directionals over 2 dropped` stayed 0.
- **Env-mapped characters.** The party's TV glasses (`bc001/bc003/bc004/bc007_megane_t01`, MatFX env) are meshes of the
  characters' skinned geometry. In b634, lit, every party member in view was skinned on the CPU for them:
  `skin cpu: atomics ... env 256` (466,944 vertices) a 256-frame window, plus the CPU env pass.
- **b635 `p4_matfx_env_ge_lit` 1:** the lit character stays GE-skinned and its env pass is drawn by the GE with the
  base pass's lights still bound (the lit colour x env texture, FIX = the coefficient, since `bind_ge_light` puts the
  material colour into the lights); the lit stream's s8 normals feed both the lights and the texture matrix, so no
  second normal stream. Same battle: 0 CPU-skinned atomics, `lit GE env batches 512` a window.
- **A b398 gap found on the way, `p4_matfx_env_grp`:** `skin_env_ge` needed the batch's original vertices, which
  `p4_skin_drop_original` (on since b398) frees once weight groups exist, so a GE-skinned env batch had no env pass at
  all, lit or not: b632 draws the glasses and other GE-skinned env maps (b542's angel Shadows) without their
  reflection. b635 draws the pass from the groups (the same vertices, the nocolour AMC set as for the base pass).
  Default -1 follows `p4_light_char`, so b632's unlit picture is unchanged until the PSP session; `p4_matfx_env_grp` 1
  alone turns it on for the unlit game.
- **Not seen close up:** the battle camera never framed a face from the front in these runs; the glasses' reflection is
  checked by the counters only. The battle frames show no artifact.
- **The grain over the battle scene** (user's screenshot, b635) is the same with both lighting switches off
  (`b635_bat_off` 128.5 / 133.5 / 136.5): not from b633-b635. Listed in [visual_issues.md](visual_issues.md).
- **Damage flashes:** not caught on a frame yet (the tank fight ended by Megidolaon in these runs).

## Issue #4: the 4/12 farmland (PPSSPP b633/b634)

`build/light/b633_0412pm3_off_r2` (both off, as b632) against `build/light/b634_on` (both on) and the PS2 picture: off,
the three characters are full-bright (white shirt, saturated red and green, cream faces); on, the clothes are shaded
and the faces pale as on the PS2. Close-ups (2D bust-ups) are not 3D and do not change.

## PSP b720 (merged with perf-alpha-pack, 2026-12-05)

Build b720 = lighting b636 + perf-alpha-pack b718. Its PGO profile was retrained on the merged source (b719
training, each scene half with both switches on). Real PSP, 333 MHz, profiling build, eDRAM extras off, FAST=1
SAMPLES=2 arms in one boot per scene. "Off" = `p4_light_world 0` + `p4_light_char 0` (the default), "on" = both 1.
The off arm ran before and after the on arm. GE busy from `p4_ge_prof 1` (docs/ge_prof.md).

| Scene | Frame off / on / off (ms) | CPU off / on / off | GE busy off / on / off |
|---|---|---|---|
| Event 107, Dojima's kitchen 4/12 | 33.37 / 33.36 / 33.36 (30 FPS cap) | 12.29 / 13.25 / 12.65 | 9.20 / 9.77 / 9.27 |
| Event 108, Samegawa flood plain (no characters) | 50.05 / 50.17 / 50.17 | 24.87 / 26.55 / 25.48 | 38.05 / 40.86 / 38.36 |
| Event 109, rain street (umbrellas) | 34.58 / 38.98 / 34.23 | 32.43 / 37.77 / 32.09 | 24.28 / 26.94 / 24.35 |
| Event 112, school gate | 33.75 / 35.86 / 34.20 | 24.82 / 29.14 / 28.08 | 21.02 / 21.94 / 23.51 |
| Event 113, farmland (issue #4) | 36.95 / 38.56 / 36.84 | 36.31 / 37.98 / 36.45 | 22.00 / 23.34 / 22.79 |
| Heaven (the save's spot) | 34.64 / 37.80 / 34.02 | 30.12 / 34.04 / 29.71 | 24.51 / 27.56 / 24.57 |
| Junes West Entrance | 36.15 / 42.93 / 36.43 | 35.23 / 40.00 / 35.56 | 25.94 / 31.61 / 28.93 |
| Tank battle 578 | 34.18 / 44.22 / 34.48 | 33.72 / 44.07 / 34.25 | 21.21 / 23.69 / 21.63 |

- **Picture** (`host0/b720/ev*_off.png` / `*_on.png`): characters are shaded by the room instead of
  full-bright in the kitchen, the rain street, the school gate and the farmland. The faces are even (no spots, no holes)
  and the 2D portraits are unchanged. On the rain street the clear umbrella is opaque white off and translucent grey
  on, with the hero's hair showing through: issue #32's PS2 picture. Nothing else differs.
- **Cost:** lighting on costs 0-10 ms a frame, mostly CPU: kitchen +1, farmland +1.6, school gate +2, Heaven +3.5,
  rain street +4.5, Junes +6.6, tank battle +10 (CPU +10.1). GE busy +0.5 to +5.7 ms. Every scene but the flood plain
  stays CPU-bound.
- **Where the tank battle's CPU goes** (counters per 256 frames, off -> on): world-direct body draws 3,392 -> 4,466,
  body time 520 -> 794 ms plus 136 ms refused for draws, static list misses 1,018 -> 1,917, 28 lists refused for size.
  Lit 0x77 geometry leaves the prepared paths (learned CALLs, static lists) more often; skin lists are unchanged.
  This is the work before the switches can be on by default.
- **Memory:** skin streams 117 -> 268 KB in the kitchen (lit streams are built next to the unlit ones). Arena use +0.4-1.3 MB
  with lighting on.
- `pressure.sh` (field 63 and Junes under refused arena blocks, freed blocks poisoned) passed with both off and both on.
- Event 108 (the flood plain) is GE-bound whatever the lighting: 38 ms of GE work, 20 FPS.

Decision: the switches stay off by default. The picture is right; the CPU cost in Junes and in battle is too high
for a 30 FPS target until lit geometry keeps the prepared paths.

## Where the lit cost goes, from the b720 counters (re-read 2026-12-06, b774 session)

The b720 tank row (+10 ms) is one 128-frame window: the "on" arm's two windows were 35.5 and 44.1 ms CPU, the "off"
arms 33.3-34.3. The steady cost in the tank battle is about +2 ms; the 44 ms window has no counter that explains it
(battle action). The counters of the "on" window against the "off" arm, per 256 frames (`session/console.log`,
b720 lines 4578213-4578726):

- **Light keys do not miss.** `world direct body why ... light 0`, `instance replay ... refused light 0`, static list
  misses `other 0` (the light hash is the last term of the hit test, counted as "other"). Changing light direction does
  not invalidate recorded lists in these scenes: the game's light sets are fixed per pass, so keying on them costs
  nothing. Taking the light words out of the lists would not remove any rebuild here.
- **Skinned lit characters** (four 0x77 geometries, v1760-v2731, the party; GE-skinned, so never on a static list):
  body time 304 -> 445 ms (+0.55 ms a frame): lit skin streams are 4 bytes a vertex larger and the GE lights them.
- **The lit MatFX env pass has no list:** `el_try` refuses an env pass with `env_light` set (`refused state 2193`), so it
  is coloured per vertex on the CPU every frame (`lit env vertices 359652`, ~1,400 a frame; VFPU since b757).
- **New GE env batches** (`lit GE env batches 258`, `from groups 258`): the glasses' reflection, missing before b635.
  This is drawing that was absent, not overhead.
- **Recording:** `static record time` 1.6 -> 35 ms, `new` misses 1018 -> 1917 for the first frames of lit entries;
  `refused size 28` are `no_slots` (meshes not in the cache yet at the first try), retried.

Next step for the lit env pass (not built): record it as a list with the GE lighting it, as b635 does for skinned
characters (`skin_env_ge`): lighting on in the recorded words, the material terms in the list (CMAT 0, AMC = colour x
ka, DMC = colour x kd, FIX blend = the coefficient), and the scene's words (ALC = ambient, light 0/1 colour and
direction) emitted before each CALL. Open point before building it: the env pass draws with WORLD = model x view and
VIEW = identity (`el_matrices`), so the light directions must go into view space, and the view matrix carries the
view window's scale: whether the GE normalizes a lit normal after that scale has to be checked on the device first
(texture generation does normalize).

### b775: the lit env pass as a recorded list (`p4_env_lit_list`, off)

Built (ff95efd) as the CPU-coloured variant, not the GE-lit one: `el_record` bakes the lit colour
(`shade_fast` x material colour x coefficient, the same values the CPU pass makes) into the list's vertices; the key adds
a hash of the light set and the model's rotation. Lighting stays dynamic: a changed light or rotation is a new key.

PSP, tank battle 578, `p4_light_char=1`, off / on / off / on, CPU ms: 45.5 / 46.3 / 44.8 / 43.0. `refused state` goes
to 0, but the first "on" arm recorded 0 lists (1018 waits) and the second 88: the tank's env atomics move, so their
rotation changes every frame, keys churn and the pass falls back to the CPU. The list only pays for static lit env
atomics. **Stays 0.** Moving lit env atomics need the GE-lit list described above (the normal-under-view-scale check
first).

### b776 on the PSP: lighting cost now (2026-12-07, s778l)

Ship pack, one boot, `p4_light_world` + `p4_light_char` off / on / off, frame ms (CPU). Moving arms replay `side_lr`
restarted per arm; every window checked for movement (camera step, collision queries).

| place | off | on | off2 |
|---|---|---|---|
| Heaven field 28, moving | 35.2 (32.2) | 35.9 (33.8) | 34.9 (31.9) |
| entrance floor 1, moving | 41.7 (41.1) | 43.0 (42.0) | 42.2 (41.2) |
| entrance floor 1, standing | 34.3 (30.3) | 38.1 (37.0) | 34.3 (30.7) |

Arena +0.1..0.6 MB with lighting, 0 refusals. The tank battle was not reached (battles start from a field, not a floor).
The standing cost is lit geometry leaving its recorded lists: static list misses `texture` 0 -> 1010 and `changed`
0 -> 355 per 256 frames, recording never settles (`budget skips` 1854), world-direct body time 7.5 -> 13.3 ms a frame.
Moving, the lists miss anyway, so lighting adds only ~1 ms. Next: why lit entries see a new raster key every frame.

### b777: settled arms, and lighting on by default (PSP, 2026-12-07, s777p / s779)

The s778l "standing +3.9 ms" was an artefact. Changing `p4_light_char` changes the cull class (`p4_cull_char` follows
it), which bumps the texture epoch: every recorded list is made again, spread over seconds by `p4_sl_record_budget`.
A temporary probe (b777, not kept) showed the misses only right after the switch; 40 s later the entrance standing ran
at CPU 29.8-30.0 ms lit against 30.3 unlit, with 0 texture / changed misses. A/B arms for this switch need a settle
time (s779: switch, 30 s, then measure with the same values).

Settled, ship pack, b776, frame ms (CPU):

| place | off | on | off2 |
|---|---|---|---|
| Junes 9/4 standing | 35.2 (30.3) | 35.1 (30.7) | (not run: time) |
| tank battle 578 | 33.6 (23.5) | 34.0 (32.6) | 33.6 (23.4) |

Fields cost 0-1.3 ms. The tank battle stays at the 30 FPS cap but its CPU headroom is gone: +9 ms CPU, mostly the lit
MatFX env pass coloured on the CPU (`lit env vertices` 2,790 a frame, the env lists refused for state: 4352 per
window) and lit GE env batches 512. Arena +0.4-0.6 MB, 0 refusals. **b777 turns both switches on by default** (the
user's goal); b777 booted to Heaven on the PSP with them on (lit env vertices counted, 33.5 ms standing).
Next: the lit env pass on the GE for moving atomics (two GE lights are free in the env pass; battles have three
directionals, so light C needs a decision).

### b778-b779: the lit MatFX env pass on the GE (`p4_env_lit_list 2`, PSP 2026-12-07, s780 / s781)

The lit env pass becomes a recorded list lit by the GE, as the base pass: ambient plus the scene's directionals on GE
lights 0 and 1 (lights 2 and 3 stay the environment-map axes). The list keeps only material terms (AMC = colour x ka,
DMC = colour x kd, blend FIX = the coefficient); global ambient and the two lights (directions turned into the view's
rigid space) are written before each CALL, so neither the light nor the model's rotation is in the key. WORLD = model
x rigid view, VIEW = the view window's scale. A light colour or material term over 1 takes the CPU pass, which stays
the reference and fallback (`p4_env_lit_list 0`).

Light C: in the tank battle the world holds two directionals (`directionals over 2 dropped 0`), so both reach the base
pass and the reflection pass; no light is merged or left out. A world with a third directional drops it in both passes
already (SCENE_DIRS 2, unchanged here).

b779 fixes the s780 control arm: world_direct.h replayed an env list learned in mode 2 after the switch went back to 0
(no `el_try` on that path). An env list now keeps its mode; a learned entry whose mode no longer matches
`p4_env_lit_list` (or whose scene light no longer fits the GE words) goes back to the body and records again.

Tank battle 578, ship pack, one boot, 10 s settle per arm, 2 kept windows of 128 frames:

| arm | CPU ms | GE wait ms | GE busy ms | frame ms | lit env vertices / window |
|---|---|---|---|---|---|
| CPU pass (0) | 31.96 | 1.85 | 17.96 | 33.88 | 713,728 |
| GE pass (2) | 26.90 | 6.82 | 17.24 | 33.79 | 0 |
| CPU pass (0) again | 32.16 | 1.80 | 17.94 | 34.02 | 713,728 |

CPU -5.1 ms (of the +9.1 ms lighting costs in this battle), GE busy -0.7 ms, frame unchanged (at the 30 FPS cap);
arena +0.1 MB, 0 refusals. Screenshots (host0/b779/s781_shot_*.png): no visible lighting change; mean
colour of the tank region 162/171/113 (CPU) vs 164/173/113 (GE), under 1%. The rest of the lit battle cost is the
lit skinned party and the lit GE env batches. **Default stays 0** until a field check (Junes, moving) and a second
battle; then 2 is the candidate default.

### b885: colour, coefficient and fog out of the list (`p4_env_live`, on)

A GE-lit env list now holds only what stands still. AMC, DMC and the blend FIX of each mesh, and the fog, are written
into the frame's list at each draw: the kept list has a RET in place of each mesh's material words and the draw CALLs the
pieces between them. The key keeps culling, depth bias, pixel mask, texture and "alpha is 255". `p4_list_check 1`
(light build too since b886) records each list again and compares the words. Numbers: [perf_status.md](perf_status.md).

### b895: scene light and material RGB out of the lists (the only way since b899)

Plain, pack, crossing and direct lists of lit meshes hold no light word any more: the directional lights are sent when they
change, the four words of light times material go with the CALL; since b902 the skins' too. Why, counts and what
is open: [list_audit.md](list_audit.md).

### b781: GE-lit env pass on by default (s782, 2026-12-07)

**Clock:** the 2026-12-07 runs (s777-s782) were at 423 MHz (user), not 333: the A/B differences hold, the absolute
ms are optimistic. b780 logs `mhz=` in every hwperf window and sets 333 back (`p4_clock_hold`).

s782 (b779, 423 MHz), `p4_env_lit_list` 0 / 2, frame ms (CPU): Heaven moving 35.39 (33.37) / 35.59 (33.04); entrance
moving 42.89 (41.79) / 42.16 (40.99); battle 512 33.76 (22.25) / 33.79 (22.40) / 33.69 (22.22) (no lit env atomics
there: env lists 0). Heaven lit env vertices 18,944 -> 3,552 a window, env lists 3 KB. No regression: **b781 makes 2 the
default**; 0 stays the CPU reference.

## World sectors (`RpWorldSector`, issue #77)

Battle arenas store their stage backdrop and floor in an `RpWorld` (`f243_002.rws` for Shadow Mitsuo, encounter 518;
flags `0x4001007d`: `rpWORLDLIGHT | rpWORLDMODULATEMATERIALCOLOR | rpWORLDPRELIT | rpWORLDNORMALS`). Most vertices of
these stages carry zero prelight (`70.5%` in `F243_002`, `57.9-69.1%` in `F244`/`F245`/`F247`) and depend on world
lighting.

`_rpSectorDefaultRenderCallBack` (`func_003c9640`, `port/rwsky.c`) now reads `curWorld->flags` (`R32(0x8872e4) + 8`),
passes `modulate` (`rpWORLDMODULATEMATERIALCOLOR`) and `sector->normals` (`RpVertexNormal`, `s8[4]`) when `rpWORLDLIGHT`
is set, clears `cull_atomic_flags = -1`, and marks `draw_world_sector = 1`:

- `scene_lights_world` / `scene_lights` filter by `rpLIGHTLIGHTWORLD` (bit 1) rather than `rpLIGHTLIGHTATOMICS` (bit 0),
  so world sectors receive only the stage lights (A and B), not character light C.
- `p4_sector_ge` 1 (default): sectors are GE-lit like other lit meshes; `put_lit_vertex` copies the s8 normal as is
  (no sqrt). The light is GE state, not in the cache key, so battle light changes rebuild nothing.
  `p4_sector_ge` 0: lighting is baked on the CPU (`shade_fast`) into 24-byte unlit `Vertex3D` (PS2 clamp order, 4 bytes
  a vertex smaller), but the light is in the cache key: PPSSPP battle 518 showed `churn light/normals` 5-12 meshes,
  6-14k vertices a frame during the intro and attacks (`cpu_lit` 386-696; b838 without sector lighting: 0).
  Normal hashing uses stride 4 (`RpVertexNormal`).
- To measure on the PSP: battle 518, `p4_sector_ge` 1 against 0, `hwperf` frame / CPU / GE wait in attacks and in
  the command menu.
