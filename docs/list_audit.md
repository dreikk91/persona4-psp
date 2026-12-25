# GE list audit: what every cache refuses, why, and what it costs (b889-b891)

Real PSP, 333 MHz, light build, 2026-12-24. RUSH and menu of tank battle 578, battles 518 and 532, Heaven while running
(field 6 2, route `side`), Junes standing (field 9 4). Nothing about the caches was changed for this audit.

## Result

1. **Geometry is not the reason.** Of about 5,240 refused draws in a RUSH 578 window (256 frames, mode 2), 5 had different
   geometry. In the other locations: none. (Pointers and counts are compared exactly, vertex contents at 8 samples.)
2. **Most refusals are pauses, not changes.** 2,616 plain-list and 2,503 crossing-packet draws a window (mode 2); two thirds of them
   had the same inputs as the atomic's draw before. A short light, fog or colour flash starts a 256-frame pause (13 s in
   RUSH) and the next flash comes before it ends.
3. **What started them are values, not commands**: scene light, fog colour, material RGB. `p4_light_patch` can already
   rewrite those words in a list, but only pack lists and the base draws of env-mapped atomics use it.
4. **The "render state changed" refusals of crossing packets are false.** The states that differed are 0, 1, 3, 4 and 9
   (none, raster, address U, address V, filter). No 3D list reads them: its texture is the material's and it always
   repeats; 0, 3 and 4 are read nowhere, 1 only by 2D and Im3D, 9 only for the screen copy. They stay as the last 2D draw left
   them, and `sl_state_key` hashes all 64.
5. **It matters in RUSH 578 only.** Refusals there cost about 5 ms a frame. Heaven running: 1.0 ms. Junes, the menus and
   532: none or nearly none. Battle 518: 0.9 ms.

## Cost per location

Mode 1 windows. "Refused" is the time of the draws themselves, not what would be saved: a hit costs time too.

| Location | frame ms (audit off) | draws measured, ms a frame | refused draws a window | refused, ms a frame |
|---|---|---|---|---|
| RUSH 578 | 48.6 | 19.5 | 6,270 | 5.4 |
| menu 578 | 33.5 | 8.8 | 0 | 0 |
| RUSH 518 (all-out attack prompt) | 40.7 | 11.6 | 1,001 | 0.9 |
| menu 518 | 33.5 | 6.7 | 0 | 0 |
| RUSH 532 | 50.0 | 4.0 | 0 | 0 |
| menu 532 | 49.0 | 1.2 | 0 | 0 |
| Heaven, running | 34.8 | 8.5 | ~480 | 1.0 |
| Junes | 33.5 | 10.1 | 0 | 0 |

Battle 532 is GE-bound: 16 ms of CPU and a 33 ms wait for the GE in the menu, 25 and 25 in RUSH. Lists cannot help it.

## RUSH 578 by reason (b891, one window)

| Cache, reason | draws | CPU ms a frame | us each | class of the cause | same inputs as the draw before |
|---|---|---|---|---|---|
| plain list, 256-frame pause | 2,783 | 2.17 | 200 | value: light 78-89%, fog colour 27-44% | 67% |
| crossing packet, 256-frame pause (direct path) | 2,933 | 1.98 | 173 | false state 80%, with fog, light and RGB 93% | 81% |
| crossing packet, 256-frame pause (body) | 414 | 0.34 | 208 | same | 0% |
| skin list, key changed, recorded | 84 | 0.85 | 2,598 | value: light, UV matrix, fog; only `texture_generation` in the rest | 25% |
| crossing packet, key changed, recorded | 52 | 0.10 | 512 | false state, light, fog, RGB | 0% |
| pack list hit, but through the body: direct path refused for state | 1,010 | 0.61 | 155 | value: fog colour 99%, light 99% | 0% |
| pack list hit, but through the body: direct path refused for light | 915 | 0.60 | 167 | value: light 98% | 0% |
| plain list hit, but through the body (state, light) | 1,041 | 0.58 | 142 | value: fog colour, light | 0% |
| run lists cut again | 3,223 | 2.67 | 212 | view 57-84%: the camera moves. Real work | |
| skin list hit, through the body | 1,098 | 1.27 | 296 | the direct path never learns a skin | 42% |

For comparison: a replay by the direct path is 44 us, and a list hit through RenderWare's body about 145 us. So a list alone
saves little; the gain comes when the atomic also stays on the direct path.

b889 measured the same scene as 2,785 plain-list pauses at 2.03 ms and 2,882 crossing-packet pauses at 2.12 ms.

## Other locations

| Location | Reason | draws a window | ms a frame | class |
|---|---|---|---|---|
| Heaven, running | plain list in a camera texture: not seen the frame before, or paused | 224 | 0.27 | command: depth write, fog on/off, blend, test. The atomic is drawn twice a frame with other states |
| | plain list, pause | 157 | 0.13 | command, same cause |
| | skin drawn twice a frame, the second one refused | 61 | 0.22 | command, same cause |
| | skin key changed, recorded | 34 | 0.22 | value: material alpha 98% |
| | skin in a camera texture | 52 | 0.21 | not cached by design |
| Battle 518, prompt | plain list cut by the guard: result never ready | 749 | 0.73 | none: the portrait's cut is never stored, so it is recorded and refused forever |
| | plain list, pause | 252 | 0.21 | value: material alpha 88% |
| All | skin list hit through the body | 256-1,280 | 0.25-2.2 | nothing refused |

## Keys

The table is the state at b889. Since b895 the rows of the plain, pack, crossing and direct caches name neither the light nor the
material's RGB, and since b894 no row names the fog.

| Cache | In the key | Written without a new list |
|---|---|---|
| plain list (`sl_draw`) | arrays, count, camera, the render and sky states a 3D list depends on (b893; all 64 + 8 before), pixel mask, switches and fog planes, whole material, light, textures | nothing; light, fog, RGB only for env-mapped base draws (`sl_env_base`); UV scale and offset (`p4_uv_list`) |
| pack list (`static_pack_try`) | the same without fog colour and, when lit, RGB | light, fog colour, RGB |
| crossing packet (`wk_*`) | as the plain list | UV scale and offset; the run lists' addresses |
| run lists (`p4_world_still`) | projection, view, near plane, options | nothing: they are cut for the view |
| direct path (`world_direct.h`) | full state key with fog colour, light, textures, camera, list identity | the matrix |
| skin list (`sk_key`) | state, material without RGB but with alpha, switches, fog planes, global `texture_generation` | bones, light, fog colour, RGB |
| env list | materials | fog, colour, coefficient (sent with the draw) |
| far proxy | geometry, rotation, light, materials | position |

## Pauses

**b900: one rule, `p4_list_still 3`** (`sl_still`, `static_list.h`) for the first five rows and the sixth: a list is recorded
again once everything it depends on has been the same for 3 frames running. Until then the usual path draws and the old list
stays, so inputs that come back (a one-frame flash) find it again. A cut's view is one more input. Gone: the churn counts,
the 256- and 300-frame pauses, `p4_env_pause`, `p4_sl_guard_still`. The table is the state before it.

PPSSPP counts, same steps and pack (`pack898_order_skins`), b899 -> b900:

| | plain draws without a list, waiting | clump atomics drawn by the body |
|---|---|---|
| Heaven, first two windows after loading | 1,275 -> 15 | the same |
| Heaven, running, three windows | 994 -> 163 | 2,791 -> 2,237 |
| battle 578, first two windows | 3,749 -> 689 | 12,041 -> 1,377 |
| RUSH 578, two windows | 623 -> 114 | 1,675 -> 1,125 |

Two bugs left with it: a list of a geometry locked in a frame over the record budget stayed and could be replayed with the old
vertices; the crossing packets' fast replays do not compare the materials, so a kept copy is now disarmed when they change.
Checks: 68-69 static lists a window and 4,700-4,804 skin and reflection lists compared, none differ; Heaven, Junes and the menu of
578 differ from b899 no more than two runs of b899 do. PSP: not measured yet.

| Where | Rule | Finding |
|---|---|---|
| plain list `static_list.h` | 3 changes, each within 8 frames of a build: 256 frames | **the count never goes back to 0** except when it trips, so three single flashes minutes apart trip it |
| pack list `static_pack_runtime.h` | same | same fault |
| crossing packet `wk_keep` | same limit, but the count restarts after 8 quiet frames | works as meant; 256 is long |
| env list | same, `p4_env_pause` 32 (was 256 until b887) | shorter pause gave -4.3 ms in RUSH |
| guard cut `gchurn` | view changed: 2 frames; twice within 32 frames: 300 | the 300-frame pause did not occur in any location |
| guard result not ready | 2 frames, then 3 still frames | loops forever for a cut that is never stored (the portrait) |
| refused while recording | 32 frames; late draw 32 | rare |
| record budget | next frame | rare |
| UV matrix with rotation | 256 | not seen |
| part split | 256, doubling to 8,192 | not seen |
| skin list | 8 frames; geometry 256 | 8 is enough |
| far proxy | 64 builds in 64 frames: 256 for all | not seen |
| direct path table | 128 when it thrashes | not seen |

## What the lists hold of the light, and what is copied for it (b892)

Counts by `p4_light_audit 1` (`port/light_audit.h`, light and profiling builds). **PPSSPP**, light build, 2026-12-24, the
3/20 save, pack `allfields_b843`: counts only, no times. A window is 256 frames.

"No word": lit meshes whose list would hold nothing of the scene light if the GE multiplied it by the material: no
prelight, or a black one with one alpha. The other lit meshes keep one word, the emissive.

| Scene | lit meshes a frame | of them "no word" | rigid / skin | lists called a frame | of one mesh | light sends a frame (after MatFX) |
|---|---|---|---|---|---|---|
| Heaven, standing | 304 | 24% | 12% / 98% | 199 | 82% | 7.0 (4.0) |
| Junes, standing | 332 | 17% | 8% / 97% | 222 | 65% | 6.0 (3.0) |
| menu 578 | 192 | 57% | 65% / 98% | 78 | 77% | 21.0 (15.0) |
| 578, attacks and RUSH | 82-149 | 41-49% | 45-58% / 99% | 17-44 | 72-79% | 5.5-13.3 (2.9-9.4) |
| 518, boss's entry and RUSH | 117-165 | 50-64% | 74-87% / 98% | 31-61 | 68-92% | 6.6-9.2 (1.3-2.9) |
| 532, attacks and RUSH | 41-63 | 72-80% | 61-69% / 94% | 18-20 | 77-84% | 4.0-6.7 (0.6-1.5) |
| 14 April after school: classroom, Junes | 105-166 | 21-60% | 3-24% / 100% | 59-94 | 74-94% | 2.0-3.1 (0) |

A light send is the first lit draw of a frame, a light that differs from the draw before (two to six a frame even at rest:
characters, scenery and world sectors have their own), and the draw after a lit env pass. The fog values never changed
within a frame.

Lists copied whole because a value in them changed (two patchers, gone since b899 with the count itself):

| Scene, its windows with attacks | copies a window | bytes a copy | words changed a copy | shared lights: no copy | one word (emissive) | material RGB |
|---|---|---|---|---|---|---|
| 578, attacks and RUSH (2) | 878-911 | 367 | 3.9 | 52% | 0 | 48% |
| 518, boss's entry and RUSH (4) | 1,173-3,808 | 334 | 2.6 | 84% | 24 copies in all | 15% |
| 532, attacks and RUSH (2) | 53-86 | 332 | 4.9 | 59% | 0 | 41% |

The saved party kills the tank within seconds, so its two windows are partly menu. On the **PSP** (b889 log, long RUSH 578)
the pack lists alone made 1,250-2,000 copies a window; their split by cause is not known there.

- **The copies are small**: 5 KB a frame at the most. Their cost is not the bus but what comes with them: the keys, the
  pause, and the direct path, which refuses a list at a new address (`W_LIST`).
- **Patching only the emissive's cache line, or sending it before the CALL, has nothing to save**: 24 of 11,562 copies.
- **The material RGB stays when the lights leave** (hit flashes): two words a mesh. 65-92% of the called lists are of one
  mesh, so those words can go with the draw, as `p4_env_live` does for the reflections.
- **Copies for nothing**: 461 of 461 while battle 578 starts, 198 of 1,789 in its RUSH, 188 of 9,634 in 518. For the pack
  lists one cause is in the code: a fog colour change copies a list that holds no fog word. `sl_base_patch` asks
  (`!light && !t->nf`), `static_pack_light_patch` does not.
- **No light over 1** in these scenes: ambient, first and second light reach exactly 1.0. Not seen yet: Megidolaon and
  story scenes with light effects (the 14 April ones made 14 copies in 29 windows). `tools/light_audit.py --logs LOG`
  takes the `light audit set` lines.

Patching the same two values, light and fog, in three more places was the first plan. The other way, taken in b894 and b895, is to take them out of the
lists and their keys once, as `p4_env_live` did for the reflections (tank in RUSH, PSP: no pause taken any more); then no
cache refuses or copies for them, and the material RGB is what is left to send with the draw. On the disc every
material factor is within 0..1 (`tools/light_audit.py`), so the GE can multiply. Over the 1,648 light
channels logged in the runs above one light gives the same level of 255 in 94% of cases on prelit meshes (rarely 2 off)
and 73% without prelight (rarely 3 off); two lights are at most 3 off. The GE's own rounding is not checked on the PSP yet.

## The fog outside the lists (b894)

`gu_mesh_begin` sends the fog's enable and its three words when they changed; recorded lists hold none of them and no key
names them. The rule, taken from FlatOut and seen in Crisis Core and Dissidia too: **a register is either in the recorded
lists or in the compared shadow, never both**; then a CALL leaves nothing about it unknown. A queued direct entry keeps the
fog state it was queued with (`WdEntry.fog`): some entries are drawn with the fog off.

PPSSPP, battle 578 in RUSH, ten windows: one fog value sent a frame, 0 fog words sent into a list being recorded, refusals
for the state 0 (crossing packets had 72 a window), lists copied for the fog colour 0. The pauses stay as they were
(about 2,100 plain, 2,600 crossing a window): light and material colour change in the same frames. So no gain is expected
from this step alone; it is the first half of the next one. Counts, not times.

`p4_static_list_check 1` compared the new recording before it was flattened and compiled with a list that was, so it had
reported every list as different since b393. Repaired; 7,466 lists compared in that battle, none differ.

## The scene light outside the lists (b895)

The same rule for the light and for the material's RGB. Plain, pack, crossing and direct lists hold neither; the keys take
the material's address, alpha, coefficients and textures (`sp_material_key`), no RGB and no light. What is sent instead:

- **the two directional lights**: once, when they changed (`live_dirs`);
- **the words that hold light times material** (0x5C ambient, 0x54 emissive, 0x90 and 0x93 the lights' colours): with the
  CALL, per mesh, bit for bit what the list held before. A list of one mesh, most of them, needs one CALL; a longer one
  is cut at each change of material (`live_sites`) as the reflection lists are since b885.

The material's words go with the light's because the scene's ambient sits in the emissive word together with the material: in a
battle's dimming it changes nearly every step, so taking only the directional lights out would have gained almost nothing. Skins kept
their words in the list and patched them there (`p4_light_patch`) until b902; now they are sent the same way.

PPSSPP counts, the old way (0) against the new (1):

| | 0 | 1 |
|---|---|---|
| RUSH 578, steady: plain draws paused a window | 1,780-2,210 | 160-520 |
| crossing packets paused | 1,750-3,300 | 0 |
| direct path refused for the key, mean | 7,235 | 1,429 |
| material words sent a frame / light sends a frame | in the lists | 115-185 / 9-26 |

- **The first two windows of a battle still pause** (plain ~1,700-2,600, pack ~2,700-4,500): the tank fades in, so its materials'
  alpha changes each frame, with it states rs8, rs14 and sky2, and then the 256 frames run out. (Not the arena, as this said before
  b898: `p4_camlog` over 1,800 frames shows no arena piece changing its alpha or states.) That is not the light; it belongs to the
  pauses (step 3 below).
- **Pictures**: Heaven and Junes, switched 1, 0, 1 in one run: equal but for what moves by itself (characters, sparkles, the TV's
  noise). The battle menu was not compared pixel by pixel: the battles ended by themselves in all six tries.
- **Checks**: `p4_static_list_check` 161 lists, `p4_light_patch_check` 6,985 lists, none differ; battles 578, 518 and 532 played.
- **PSP (2026-12-24, light build b897, 333 MHz, RUSH 578, `pack898_order`, the drawn tick), one fight each:** both off 41.25 ms
  median, 43.6 mean, P95 56.75, P99 84.75; both on **37.75, 38.8, 47.75, 66.75**. So -3.5 ms by the median; repeated fights of one
  arm differ by 0.5. The size is less sure than the sign: with the old pack b891 -> b897 the mean fell by 2.6 (43.2 -> 40.6), not 4.8.
  Fog alone was not run.
- **b899: the old way is gone**, with `p4_fog_live`, `p4_light_live`, `p4_env_base_patch`, `p4_pack_ring` and the two patchers that
  copied lists (-300 lines). One rule for every rigid list: nothing of light, RGB or fog inside.
  PPSSPP against b897: Heaven, Junes and the menu of 578 differ no more than two runs of one build; 68 static and 4,352-4,818 skin
  and reflection lists a window compared in RUSH, none differ. PSP: no loss, no fault in the picture (RUSH 36.75 ms, Junes 27.75,
  medians, with the pack of [guard_offline.md](guard_offline.md)).

- **b902: skins too.** A skin list holds no light, RGB or alpha word; `live_call` sends them with the CALL, and `p4_light_patch` with
  its fixed light blocks is gone (-230 lines). The material's alpha still picks the passes, so it stays in the key
  (`p4_skin_alpha_patch` takes it out). PPSSPP: Heaven, Junes and battle 578 as two runs of b900 differ; hits and records the same.
  `p4_skin_group` cancels a character by turning its CALLs into NOPs, as many as it has.
- **b903: characters with a MatFX env map get a list, and their faces move.** The reflection's draws are recorded with the base
  draws; the texture matrix, which follows the camera, goes before the CALL (one env frame a character; several: no list). Texture and
  coefficient are in the key. Found on the way, old: a skin list kept the UV offset it was recorded with, so eyes and mouths that
  are an animated UV offset stood still until something else made the list again. The offsets are written at each replay now, as in rigid
  lists (`SlUv`). PPSSPP: `p4_list_check` found it (1 word of 1,709, in Heaven); after the change 0 of 2,000-5,900 lists a window
  differ; the env-mapped character of battle 578 replays its list in 253-256 of 256 frames.
- **b904: characters on a short path, their lists kept through texture changes and fades (-1.0 ms on the PSP).** `p4_skin_direct` calls
  `draw_skinned_ge` from the two walks that hold every character (the field passes and the clump callback, `wd_body_call`), without
  the render callback and `atomic_render_body`. `p4_skin_tex` and `p4_skin_alpha_patch` are on: the first alone was behind 75 of 80
  lists recorded a window in RUSH. The test for a black prelight, which read every vertex colour of such a character each frame, keeps
  its yes for 32 frames. PPSSPP, RUSH 578: lists recorded a window 74-108 -> 0-1; characters on the short path 1,450-1,536 of
  1,450-1,536; no list differs in Heaven, Junes and battles 578 and 518. By the PSP times of b889 (2.6 ms a record, ~0.1 ms of walk a
  character) this should be about 0.8 + 0.4 ms a frame in RUSH: an estimate. A/B: the three switches.
- **b900 and b904 on the PSP (2026-12-25, light builds, 333 MHz)**, RUSH 578, `hwft d`, ms (median, mean, P95, P99; buckets of
  0.5 ms, 384 frames a round): b899 36.75, 38.2, 47.25, 69.75; b900 36.75, 38.1 / 38.35, 47.25 / 46.75, 68.75 / 71.25; b904 36.25,
  37.3 / 37.0, 45.75 / 45.25, 65.75 / 61.25. **b900's one rule costs nothing; b904 -1.0 ms by the mean.** Heaven running: 32.3, 32.3,
  32.5, no change.

## Proposed order, one change at a time

Estimates for RUSH 578, not measurements. Each step: A/B on the PSP, picture compared, `p4_list_check` clean.

1. **Done (b893).** Render states 0, 1, 3, 4 out of the state key: `sl_state_key` hashes only the 11 words a 3D list depends on and the
   fog's four. Small on its own (light and fog change in the same frames), but needed for 3.
2. **Done (b894, b895, b899): -3.5 ms on the PSP.** Not three more patchers for plain lists, crossing packets and the direct path, but
   fog, light and RGB out of all of them at once. The draws it frees: 2,783 plain, 3,347 crossing, ~3,000 direct; up to ~3.5 ms.
3. **Done (b900, PSP to measure).** One rule in place of the four pauses, the section "Pauses". The record budget stays.
4. The portrait's guard cut: find why it is never stored (0.5 ms at the prompt).
5. **Done (b902-b904, PSP to measure).** Skins: light out of their lists, MatFX ones in lists, the short path.

## How to run it

`p4_light_audit 1`: the counts of the b892 section above, `li ...` lines every 256 frames; the header of `port/light_audit.h` says
what each means. It costs time per draw: take no times with it on.

`p4_list_audit` in light and profiling builds (`port/list_audit.h`): 1 counts and times (+2.6 ms a frame in RUSH), 2 also
compares the inputs (+9 ms; take no times from it). Every 256 frames:

- `la answers CACHE: answer n ...`; `la row` one line per draw kind, cache, answer and `sp_why`, with count and time;
- `la chg`, `la cmp` (mode 2): the class and the inputs that differ from the draw the list was recorded for; `unk`: no such
  draw seen yet; `still`: same inputs as the draw before;
- `la states`: which render states differed; `la top`, `la tpc`: the most expensive atomics.

A draw's time is its own, without the draws nested in it. Times come from one or two windows a location.
