# Rejection audit (b856-b858)

This page records why objects still miss the prepared GE display lists, and what that costs on the PSP.

## How to run it

Use a profiling build (`P4_HW_PROFILE`) and poke `p4_cov_census 2`. Every 256 frames the game writes these lines (all costs are per 256 frames):

- `ra row CLASS PATH wWHY NAME mMISS: n calls v vertices us cost pct | gsame gch M S L`
  - One row for each RenderWare body outcome, keyed by class, path, `sp_why` and the list miss key.
  - The columns after the `|` compare each draw with the same atomic's previous draw:
    - geometry same / geometry changed (pointers and 8 samples of the vertex, normal, prelit and UV arrays);
    - matrix changed;
    - materials changed (texture, colour, MatFX UV matrix);
    - light changed.
- `ra top ATOMIC gGEOMETRY vN mMESHES fFLAGS CLASS PATH wWHY mMISS: n fr us | gch M S L`
  - The 20 most expensive atomics that end off prepared lists and packets.
- `ra total body us`

The miss codes are:

| Code | Meaning |
|---|---|
| 1-7 | `sl_draw` key miss: 1 no list, 2 arrays/camera, 3 locked, 4 state, 5 materials, 6 texture, 7 bits/light |
| 8 | split (the entry is not inside the guard band) |
| 11 | skinned: skin list hit |
| 12 | skinned: list recorded |
| 13 | skinned: key miss |
| 14 | skinned: second use in one frame |
| 15 | skinned: retry |
| 16 | skinned: refused |
| 17 | skinned: a bone outside the guard band |
| 20 + CW_* | skinned, CPU path: why the CPU skins it |

`sp_why` names are printed beside the code (see `ra_why_name` in `port/cov_census.h`).

Do not run `p4_cov_census 2` for timing. The hashing makes the frame about 1 ms slower.

## PSP results, s857 (b857, 333 MHz, `p4_cov_census 2`)

Costs are per frame.

| Scene | Body total | Largest rows |
|---|---|---|
| Heaven run | 5.4 ms | skinned characters, skin-list **hit**: 2.6 ms (7 atomics); crossing world packets replayed (`w63`): 1.25 ms, which is CPU clipping (`gclip`); far stand-ins (`w33`): 1.2 ms on average, every draw a rebuild of about 7 ms; translucent list hits (`w4`, 5 a frame): 0.56 ms |
| Junes | 3.1 ms | skinned skin-list hit: 2.3 ms; 2 atomics with **no list entry** (`w22`): 0.56 ms, with geometry, matrix and material unchanged |
| Tank 578 | 2.7 ms | skinned skin-list hit: 1.8 ms; skinned with an env map (`w30`, no skin list): 0.42 ms; an fx atomic whose vertices change every frame (`w64`): 0.48 ms |

Findings:

- **Skinned party models.** The "4 GE-skinned scenery atomics" from b855 are the party members: v1773, v1829, v1760, v2731, v1933 and two small parts. They already replay their skin lists (miss 11), and the geometry never changes. The cost of a hit is about 0.45 ms a model:
  - pose materialisation (`0x10c`): about 0.07 ms;
  - bone words and their write-back (`0x10b`): about 0.03 ms;
  - key (`0x10a`): about 0.02 ms;
  - not yet attributed, about 0.08 ms: frame, camera and matrix setup plus the stall flush. The b858 markers `0x115` and `0x116` split this part.

  This is the Xenosaga "state only" case already, so the remaining cost is per-hit overhead.
- **Far stand-ins (`fp_try`) on moving lit decor.** A lit stand-in bakes in the model rotation. A turning or moving atomic changed its key on every draw: s857 shows 43 draws and 43 builds, at about 7 ms each. b858 adds `p4_fp_stable` (default 1): a stand-in is built only when the atomic's key repeats from one far draw to the next.
- **No-entry atomics (`w22`).** `sl_find` used 2-way sets, so an atomic whose pair was already used that frame got no entry and took the full body every frame. b858 makes the static-list table 4-way (`SL_WAYS`); `world_direct.h`'s peek follows the same layout.
- **Crossing world packets (`gclip`).** 1.4 ms a tick in the b855 tree, and the next large target. The geometry is the same each frame; only the view changes. The GE discards triangles that go past its guard band, so the large triangles near the camera are clipped on the CPU. Splitting large triangles offline in the pack (so no run needs a cut at the near distances the game uses) would keep these on the packet path.
- **Skinned with an env map (`w30`). Done in b903.** The skin list refused `env_ge`. Recording the env pass into the skin list is state only (light and texgen words).

## Status

The b858 changes (`p4_fp_stable` and the 4-way table) **have not been measured on the PSP yet**. Session s858 lost the PSP: after the reset, USB did not reconnect.

## b859: battle light and fog colour as patched words (`p4_light_patch`, on)

Gone: b899 for every rigid list, b902 for skins. No list holds light, RGB or fog any more ([list_audit.md](list_audit.md), b894,
b895, b902); `p4_light_patch_check` is `p4_list_check` now.

PPSSPP census (b858, `p4_cov_census 2`) of the Mitsuo arena (battle 518) and the tank battle (578) with attacks: the
arena's whole pack lists missed their key on every flash. The geometry never changed (`gch 0`); what changed was the
scene light (`L`) and render state 15, `rwRENDERSTATEFOGCOLOR`, which the battle fades during skills. After 3 misses in 8
frames a list took RenderWare's body for 256 frames (`w51` churn wait).

- A pack list recorded with `p4_light_patch` keeps each mesh's light as one fixed block (`ge_light_words`, mesh.h:
  material and ambient colours, both directional lights with their enable words; an off light's words are zero). The
  blocks are found in the finished list (`sl_lt_sites`).
- The pack list's state key leaves out the fog colour (`sp_state_key`); the entry keeps it in `fogc`.
- When only the light or the fog colour differs, the list is copied with the new light blocks and fog colour words
  (`static_pack_light_patch`); the old list is buried. No new recording, no churn.

PPSSPP, battle part of each run, per frame (counts, not timing):

| Battle | churn wait, off | churn wait, on | state / light key misses, on |
|---|---|---|---|
| Mitsuo 518 | 8.6 | 2.6 | 0 / 0 (patched up to 2262 lists and 2188 fog words a window) |
| Tank 578 | 6.4 | 4.3 | 0 / 0 |

What still churns is the material key (material colour changes, up to 167 misses a window), and skinned characters
re-record their skin lists (`m12`: light and material are in `sk_key` too). Heaven standing looks the same with the switch
on and off. Not measured on the PSP yet.

## b860: material colour and skin lists patched too

- The material key of a whole pack list keeps the colour alpha and leaves out its RGB (`sp_material_key`); the RGB goes
  into the light block, so a material colour change is a patch, not a record. When a patch is not possible (light blocks
  or fog words not found) the list is recorded again (`why 3`); b859 replayed it with the old fog colour then.
- Skin lists: `sk_key` leaves the light, material RGB and fog colour out of the key and returns them as `vary` (local to
  the draw: the grouped path, the instance loop and the record all use the vary made with their own key). Each of the 3
  copies remembers the vary it holds (`bvl`, `bvf`); a replay patches only a copy that differs.
- The light block and fog word offsets are found once, when the list is kept (`sl_lt_sites`, `SlLt.at` / `fat`); a patch
  writes those words only (`lt_write`) and writes back only their cache lines, not the whole list. A pack patch copies the
  list and writes its UV words again (`sl_uv_write`), so a copy never holds old UV words.
- `p4_light_patch_check 1`: a list that would be patched is patched, then recorded fresh, and the two are compared word
  by word (`lt_compare`; address commands and bone words left out). PPSSPP, battles 518 and 578: 9381 lists, 0 differ.

| Battle, PPSSPP, us a frame of body time | off | on |
|---|---|---|
| Mitsuo 518: arena churn wait (`w51`) | 264 | 0 |
| Mitsuo 518: skin re-records (`m12`) | 435 | 164 |
| Tank 578: arena churn wait | 170 | 100 |
| Tank 578: skin re-records | 151 | 77 |

`tools/psp_stress.py build/psplink_b860 --warps 6 --battle 518`: no crash. Seen on the way, not from this change: in
Heaven the hero's dark jacket looks white from behind (b858 too). It stays white with every one of `p4_skin_list`,
`p4_light_patch`, `p4_light_char`, `p4_skin_regroup`, `p4_skin_pack`, `p4_skin_nocolour`, `p4_skin_wsplit`,
`p4_skin_flat`, `p4_skin_split`, `p4_skin_disk`, `p4_matfx_env`, `p4_matfx_env_ge`, `p4_matfx_env_ge_lit`,
`p4_skin_alpha`, `p4_ge_skin`, `p4_cull_char`, `p4_skin_sticky` at 0 (poked at 25 s, before Heaven loads). In Junes and
the bathhouse the jacket is dark. Open: compare with the PS2 in Heaven.

## b860 audit: what still re-records or falls back in battles 518 and 578

Build `build/psplink_b860a` (b860 plus `p4_key_census`, port/key_census.h, profiling builds only; the release `.text`
is byte-for-byte the size of b860's). PPSSPP, battle part of `census_series.py mitsuo518 tank578` with repeated
attacks; counts per 256 frames, times are PPSSPP's and only relative.

Every RenderWare body row in both battles has `gch 0`: no atomic's geometry data changed. What changes is GE state
(material, state, light). The rows by cost:

| Battle | Row | us/frame | What it is |
|---|---|---|---|
| 578 | `env plain w0 list-key m1` | 624 | env-mapped arena atomics: the MatFX env matrix follows the camera, so the material key misses every frame (`M 44` of 54 frames) |
| 518, 578 | `skin geskin w98 m11` | 346, 338 | skin list **hits** (bone words written each frame), not a fallback |
| 518 | `alpha plain w6 zwrite/blend` | 203 | translucent atomics with depth write and blend, refused by design |
| 518, 578 | `skin geskin w98 m12` | 168, 77 | skin list records (below) |
| 578 | `lit pack w51 pack-churn-wait` | 120 | ~22 one-triangle arena atomics; their material changed in the battle's first frames (`M 27`), 256 frames on the packet path (not RenderWare) |
| 578 | `env envlist w0` / `skin geskin w30 env` | 82 / 80 | env lists missing their key; skinned characters with an env map (the skin list refuses env) |
| 578 | `skin geskin w98 m14` | 56 | the same skin geometry twice in a frame (identical Shadows): the second draw has no list |

Skin list re-records (`key census skin why`), in total over the battle windows:

| Reason | 518 | 578 | Patchable? |
|---|---|---|---|
| `texture_generation` changed (any texture made or freed anywhere, e.g. skill effects) | 181 | 106 | yes: test the list's own textures, as pack lists do (`sl_tex_same`) |
| material colour **alpha** (character fades) | 77 | 44 | partly: alpha can switch blend and alpha-test passes, so not a plain word patch |
| render state: rs14 (fog enable) with sky2/sky3 (blend) | 11 | 2 | no: different passes |
| new geometry (first draw) | 11 | 8 | genuine |
| twice a frame (not records, no list) | 269 | 508 | `p4_skin_instances` exists (off) |
| camera, light, RGB, fog, bits | 0 | 0 | patched since b860 |

Pack lists in battle: key misses are 0 to 2 a window (rs 1, 3, 4, 9 texture and addressing once each).

Memory work while attacking (518, the busiest window): 2513 pack list copies (851 KB copied and written back), 2858
`sl_bury`, 18 GE waits when the grave was full (`pipe_texture_wait`), 64 skin records (1.36 MB allocated), about 5500
write-backs (mostly the skin bone words of each replay, 2 to 3 MB). Skin patches are in place (no copy). A pack patch
copies the whole list because the GE may still read the old one.

Open, by estimated gain over work:
1. Skin lists keyed by their own textures instead of `texture_generation`: most skin records, small change.
2. Env matrix words patched in env lists (as the UV words of `p4_uv_list`): 0.6 to 0.8 ms in battle 578, medium.
3. Pack light patches in place over three copies (as skin lists) instead of copy and bury: removes the copies and
   the grave-full GE waits, medium.
4. Skin material alpha: needs the pass structure to match, larger; check mode first.
5. Twice-a-frame skins: A/B `p4_skin_instances 1`.

The hero's white jacket in Heaven is not from these paths and is in PPSSPP from b828 at least (see above).

## b861-b864: the audit's follow-ups (all new switches off by default)

PPSSPP, battle part of `census_series.py`, sums over the battle's 256-frame windows (the battles differ from run to run:
compare per window, or per patch). Profiling builds had 312 bytes of `.bss` left before `.p4image` at b864 (824 at b865).

**1. `p4_skin_tex` (b861, on since b904).** A skin list keeps the rasters it binds (`bind_raster` notes them while it records, as
for static lists since b439) with their own generations, and its key leaves out the global `texture_generation`. A
raster that is freed or changed bumps its own generation (`raster_changed`), so a list that bound it, or that names a new
raster at the same address, still misses (issue #24). `p4_skin_tex_check` records again each replay that only this switch
kept and compares it word for word, texture and CLUT addresses included (`lt_strict_tex`).

- The check found a key hole older than this work: `hash_words` (FNV on words) moved a change only upwards, so a
  word's high bits (a colour's alpha, a float's sign and exponent) reached only the hash's top bits, and several words'
  changes cancelled there. A character fading in 0x20 steps over 4 meshes had the same skin key at alpha 0x20 and 0x40
  (`5d5635dd`) and replayed the old alpha. b862 adds an xor-shift to each step (every key using `hash_words` changes
  value, none is kept on disk) and mixes the RGB hash of `sp_material_key` the same way.
- After the fix: skin texture checks in battles 518 and 578, Heaven and Junes, and `psp_stress.py --warps 8 --battle
  518` (field loads free and make textures): 0 differ, no crash.
- Mitsuo 518: texture re-records 67 in 4 windows (off) -> 0 in 7 windows (on); 10057 replays kept through a
  `texture_generation` change.

**2. `p4_pack_ring` (b861, off; b864 pause; removed in b899: pack lists are not patched any more).** A pack list patched again within 16 frames of its last patch gets 4
copies, patched in place from then on: a patch takes the copy the GE stopped reading longest ago (at least 3 frames, the
GE reads a list up to 2 frames late), writes only the light blocks and fog words that copy does not hold, and writes
back only those lines. A list with UV words keeps the b860 copy. A list patched more than once in a frame (all copies
busy) goes back to copies for 256 frames (b864: before that pause, 155 rings a window were made and dropped again).

| Mitsuo 518, PPSSPP | ring off (7 windows) | ring on (8 windows) |
|---|---|---|
| pack list copies | 877 (281 KB) | 80 (26 KB) |
| patches in place | 0 | 5130 |
| `sl_bury` (all lists) | 1997 | 1557 |
| GE waits (grave full) | 6 | 3 |
| rings made / busy | - | 156 / 1 |
| ring memory, peak | - | 162 KB |

`p4_light_patch_check` with the ring on: 5919 lists in the battles and 3884 in the stress run, 0 differ.

**3. Env-map matrix patching: not needed.** The env lists already make their coordinates on the GE from the camera, which
is not in their key (refused `frame` 0 in every window). What misses for the tank's env atomics is the pass state and
the material: static list key census in battle 578: render state 8 (z write) 104, 14 (fog enable) 91, sky2/sky3 (blend)
103, 15 (fog colour) 32; material alpha 59, RGB 49. The audit's earlier reading (the env matrix) was wrong. The RGB and
fog colour part could take the b860 patch in static lists; z write, blend and fog enable change the passes.

**4. `p4_skin_instances 8` (b761, stays off).** Twice-a-frame skins: 508 -> 0 (tank), 278 -> 0 (Mitsuo); instance lists
up to 173 KB; but skin records go up (tank 157 -> 236 in 4 windows, Mitsuo 46 -> 77 a window) because each instance list
records its own material alpha changes. `p4_light_patch_check`: 8741 lists, 0 differ. A PSP A/B decides.

**5. Skin material alpha (investigation, nothing changed).** b864's alpha probe compares a list recorded again for the
materials' alpha alone (render state, textures, other material parts equal) with the old list: such records over the
runs (640 in all), every one the same words but the AMA alpha words (0 length changes, 0 other commands). So an alpha patch is pass
compatible in every case seen. To keep it safe the key would keep an alpha class per material (opaque / 0 / between,
which decides the alpha test passes in `draw_tested`) and move the exact alpha into the light block patch.

Remaining invalidations after 1-2 (Mitsuo, 8 windows): skin alpha 83, skin state (fog enable + blend) 11, new skins 11,
twice-a-frame 269; pack keys 3; GE waits 3.

## b865: skin alpha patch, instances again, env atomics census (new switches off)

PPSSPP, battle part of `census_series.py` (per window: the battles differ from run to run). Profiling `.bss` margin 824
bytes (b865 moved `slo_top`, `prof_mono` and the collision check traces to the heap).

**`p4_skin_alpha_patch` (on since b904).** The materials' alpha leaves the skin key (as their RGB did in b860) and goes with the
light block patch: the AMA word is written by `lt_write` like the rest of the block. What the alpha decides in the
passes stays in the key as a class: while a list records, each batch asks `tested_class` (`draw_tested`'s choice, now one
function) for the alphas around the current one that choose the same passes (one pass, two, or one untested), and the
list keeps that range per mesh. A material alpha outside its range records the list again. Not with the pixel mask on
(`bind_mask` writes the alpha as the stencil reference); key bit `key[5]` 8 keeps the two kinds of list apart.

| PPSSPP, skin records a window | off | alpha patch | instances 8 | instances 8 + alpha patch |
|---|---|---|---|---|
| Mitsuo 518 | 54 (272 / 5) | 37 (184 / 5) | 76 (380 / 5) | 33 (228 / 7) |
| tank 578 | 40 (161 / 4) | 23 (136 / 6) | 49 (245 / 5) | 29 (115 / 4) |

- Skin key misses on materials: Mitsuo 94 -> 0, tank 50 -> 0. Misses out of an alpha range: 0 in every run.
- `p4_light_patch_check` with the patch: 7982 + 1713 lists in the battles, 3880 in `psp_stress.py --warps 8 --battle
  518`; with instances 8 as well: 1828 + 7372 lists and 3882 in the stress run. 0 differ, no crash.
- Instances 8: twice-a-frame skins 270 -> 0 (Mitsuo), 508 -> 0 (tank). With the alpha patch the extra records that
  kept it off (each instance recorded its own alpha) are gone: fewer records than without instances. Instance lists up
  to 173 KB (Mitsuo), 67 KB (tank); lowest free heap in the battle 2469 KB against 2579 KB without (Mitsuo).
- Memory work, Mitsuo a window, off -> instances 8 + alpha patch: `sl_bury` 171 -> 143, write-backs 2064 -> 1915 KB,
  GE waits 1 in either run.

Both stay off for the PSP A/B.

**`p4_env_census` (profiling, off): env-mapped atomics.** Per atomic and pass (base list, env pass), per window: distinct
pass states, distinct full keys, key changes, and the hits an LRU of 1-4 list variants per atomic would get.

| PPSSPP | draws | key changes | hits, 1 / 2 / 3 / 4 variants | distinct states (max a window) |
|---|---|---|---|---|
| tank 578 base | 6543 | 978 | 5497 / 5497 / 5497 / 5497 | max 3 an atomic in battle |
| tank 578 env pass | 6733 | 709 | 5956 / 5956 / 5956 / 5956 | max 3 |
| Mitsuo 518 base | 2485 | 734 | 1723 / 1739 / 1743 / 1743 | 16 (one atomic) |
| Mitsuo 518 env pass | 2501 | 332 | 2137 / 2139 / 2144 / 2146 | 16 (one atomic) |

A key that changes is a new key nearly every time (16 distinct keys, the census's cap, within a window): the colour
fades and light flashes step through new values, and the render state changes only 1-3 times an atomic. Caching 2-4
variants would save 0 records (tank) or 20 of 762 (Mitsuo base). Not worth building; what would help is the b860 patch
(light, RGB, alpha) in the static lists these atomics use.
