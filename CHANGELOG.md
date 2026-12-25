# Changelog

## b959 pre-release (2026-12-25)

Two issue fixes on top of b958. Host validation: [docs/build_validation_b959.md](docs/build_validation_b959.md).

- Shiroku Store: the screen stays black until the entering animation, instead of showing the sky and the bare shop first (#78).
  The shop's black cover sets only the two blend factors; on the PS2 they also set the blend mode, here it kept the sky's
  additive one, and additive black covers nothing. Every draw that sets only the factors now follows the PS2.
- Sound of the title logo (#74), and 172 short battle sounds that come with the party members' models: they lie inside
  other game files and were never put into the sound pack. **Needs a full preparation in a new output folder**; for an older
  installation it is enough to copy the new `SOUND` folder over the old one. **Build EBOOT only** does not add them.
- `tools/psp_scene.py ... screen N` opens the town map, the food court, Daidara, Shiroku or the Velvet Room.

## b958 pre-release (2026-12-25)

Issue fixes reported against b829 and b830, and faster battles, fields and title screen. Host validation:
[docs/build_validation_b958.md](docs/build_validation_b958.md).

**The packs changed: prepare them again.** To update an older installation use **Build EBOOT only** with **Also prepare
strips and other resource packs** on. `p4static.bin` grows from about 105 to 145 MB.

### Issues

- Battle: shadows are translucent as on the PS2 and lose the static ball beside each character (#51); the short fade between
  attacks of one character no longer flashes white (#62); the All-Out Attack screen and the cut-ins fill 16:9 without cropping
  or stretched faces (#52, #67); Enemy/Player Advantage is no longer stretched (#79); the Shadow Mitsuo arena is lit
  instead of black (#77); the portrait in the All-Out Attack prompt no longer flickers.
- TV World: the CRT effect is back (#71), and reads the previous frame as the PS2 does; the area lighten and blur effect is back
  (#76); the heat shimmer of the Steamy Bathhouse, many layers on one screen, costs less (#80).
- Fields: the main character's shadow no longer disappears outdoors (#73); baked shadows no longer flicker against the ground (#68).
- Interface: the date, weather and time of day have their proportions and line up (#72); the Help pop-up's text is centred
  (#75); the 6th floor's name in dungeons (#63).
- Social Links: points given by a message were lost, so the Devil and Temperance links stopped advancing (#83). Not checked with a save
  from the report yet.
- Title screen: 12 -> 20 FPS on the PSP (#82). Still below 30.
- The confirm button follows the PSP's system setting, X or O (#20).
- **Prepare P4**: a full installation is about 1.9 GB smaller. Two unused movies (#69), 53 unused Persona 3 FES tracks (#70) and
  the second copy of the converted audio and video inside the game archives are left out (`DATA` 2862 -> 1151 MB). After an
  update of an older installation the files `ENV.0`, `BGM.0` and `ZZZZZ.BIN*` can be deleted; `DATA.*` shrinks only with a
  full preparation in a new output folder.
- Still open in b958, fixed in b959: missing sound effects on the title logo (#74), the Shiroku Store's delayed entering
  animation (#78). The b958 notes also named weather effects (#10) by mistake: rain, cloudy sky and fog are drawn, but were not
  compared with a PS2. Teddie's missing portrait and late spell textures from #63 were not looked into separately.

### Speed and details

PSP at 333 MHz: RUSH in the tank battle 17 -> about 23 FPS (b884 -> b898, light builds). Newest first:

- Title screen: 12 -> 20 FPS on the PSP. The light through the windows is masked only where its picture has something to show
  (`p4_mask_tiles`), with 32 levels instead of 256 (`p4_mask_title_low`).
- HUD sprites and letters that follow each other are drawn together (`p4_ui_defer 2`, now on). PSP: 0.5 ms less a drawn tick in
  RUSH in the tank battle, 1.0 ms in its command menu, 0.35 ms standing in Heaven.
- Preparing the packs is faster and gives the same files byte for byte (6 cores): 2D images 5:48 -> about 10 s (the palette match
  in C, `p4meshopt.dll`), the static pack 119 -> 59 s with the new order of triangles (all cores). Fixed before
  release: in the players' package the static pack step missed a module (since b883) and hung at its end (b898).
- The static pack's runs carry the box of what they show and their longest edge, so the PSP looks at far fewer vertices beside
  the screen, and triangles are grouped by place where the order cannot be seen. PSP: tank battle in RUSH -1.5 ms a drawn tick,
  Heaven -0.7. **Prepare the packs again**; the old pack still works without the gain.
- Fog, scene light and material colour are sent with the draw, not held by the prepared lists of scenery, props and characters, so skill
  flashes, dimming and fog fades no longer refuse or copy them. PPSSPP, tank battle
  in RUSH: draws waiting out a pause 1780-2210 -> 160-520 a window, arena scenery 1750-3300 -> 0. PSP: -3.5 ms a drawn tick there.
- Fixed: eyes and mouths of characters that are an animated texture offset stood still while the character was drawn from its
  prepared list. Characters with a reflection (glasses, some Shadows) are drawn from a prepared list too.
- One rule for when a prepared list is made again: its inputs have been the same for 3 frames (`p4_list_still`). Before, a short
  flash or fade could switch an object's list off for 256 frames. PPSSPP: draws waiting without a list, first ~17 s of the tank
  battle 3,749 -> 689.
- Characters keep their prepared lists through fades (`p4_skin_alpha_patch`) and through texture changes elsewhere
  (`p4_skin_tex`), and are drawn without RenderWare's walk (`p4_skin_direct`). PPSSPP, tank battle in RUSH: character lists
  recorded again 74-108 -> 0-1 a window. PSP: -1.0 ms a drawn tick there, Heaven the same.

- Fixed: list keys missed changes in the top bits of a word (a material's alpha, a float's sign): a fading character
  could replay the previous step's alpha. `hash_words` now mixes them down.

- In battles, the characters keep their prepared lists through skill flashes and material colour changes. PPSSPP counts, Mitsuo
  battle: character re-records 435 -> 164. `p4_list_check` (light and profiling builds) compares kept lists with fresh ones.
- `p4_uv_list` (on): scenery with animated texture coordinates (Heaven's ground, the TV World patterns) is drawn from
  prepared lists and world packets instead of RenderWare's per-frame path; only the UV scale/offset words change each
  frame. Heaven running about 4.5 ms less CPU a frame, tank battle about 1.2 ms (PSP, 333 MHz).
- The static pack (`p4static.bin`) holds every field in world form, not only the battle arenas: running in Heaven costs
  about 2.3 ms less CPU a frame (PSP, 333 MHz). The file grows from about 105 to 144 MB. **The packs changed: prepare them
  again, an EBOOT-only update keeps the old pack.** `--battle-world-only` builds the old set.
- `p4_world_batch` (on): scenery crossing the guard band is classified together, then drawn; Heaven -0.6..-0.8 ms CPU.

## b830 pre-release (2026-12-15)

Issue fixes reported against b829. Host validation: [docs/build_validation_b830.md](docs/build_validation_b830.md).

- Battle: shadows keep the arena's rainbow parallax inside them (#51), the battle transition plays again (#56), the
  camera fade between battle shots fades instead of flashing the background colour (#62), the All-Out Attack and
  other cut-in screens are no longer cropped at 16:9 (#52), the Persona level-up effect sits in place (#53), no green
  tint on the main character's turn (#59), the Persona select highlight and its yellow shadow are back (#60).
- Crash in Yukiko's Castle during a random encounter after floor 5 (#63): battle AI prototypes fixed.
- Chie's HP/SP at level 13 read as a pointer, so her MP bar showed empty (#65).
- Title screen crossfade (#55), the previous area name masked during field changes (#57), the TV World's red and
  black pattern animates again (#50, animated texture UVs), Shuffle Time background detail (#58).
- Arcana Chance slowdown (#49): particle preparation, skipped-tick particle tanks and effect math moved to native
  code and the VFPU. VU0 translation: masked lanes and fused vector idioms.
- `p4_shadow_direct` on by default for battle shadow meshes.
- **Prepare P4**: the unused 742 MiB `ZZZZZ.BIN` container is no longer copied (#66); an existing installation can
  delete its `ZZZZZ.BIN*` files. The packs did not change since b829: use **Build EBOOT only** to update a b829
  installation.
- Not yet established: the XMB EBOOT was not run on a PSP; the fixes wait for the reporters to confirm them.

## b829 pre-release (2026-12-10)

Everything since the b632 pre-release (b633-b829, sections below). Host validation:
[docs/build_validation_b829.md](docs/build_validation_b829.md).

- Issues fixed: #27 and #36 (camera inside walls: half the wall triangles were dropped), #30 and #44 (Shuffle Time
  D-pad), #31 (game broken after PSP sleep), #32 and #4 (character lighting, umbrella), #34 (fishing bubble), #37
  (stretched scene transition), #39 (save menu details), #40 (Social Link card and rank-up text), #41 (mini-map
  mask), #43 and #46 (Social Link status crash: both reports are the same crash), #48 (misplaced "!" bubble). #38
  (battle crash in Kanji's Sauna): the frame display list can no longer overrun (b721); a device report is still
  needed to confirm.
- Speed, real PSP at 333 MHz, profiling builds (different sessions and routes, so read them as approximate):
  - Junes food court event (04/17): 72.9 ms (13-14 FPS) at b632 -> 33.7 ms (30 FPS cap), b710: bounding spheres
    doubled once per model copy are repaired.
  - Junes CPU: field shadow cameras drawn from prepared shadow meshes, 28.4 -> 21.8 ms (b794).
  - Field 20 entry: worst frame 274 -> 46 ms (b776, static lists not recorded while the view moves).
  - World geometry from the offline pack: GE time at Junes 20.6 -> 15.1 ms, Heaven 20.8 -> 15.8 ms (b811 -> b813,
    one strip a mesh instead of one per 8 triangles); fast replay of unchanged world packets (b815).
  - b819-b829: particles (-0.4 ms), orbit tilt (-0.2 ms), merged PRIMs and kept 2D state (-0.7 ms CPU on the Heaven
    run). Heaven, Junes, field 6 and field 20 now hold 31-37 ms CPU standing (b817).
- Picture: PS2 character lighting on by default (b777), filtered mip levels for palette textures (b808: thin lines
  such as hallway floor planks no longer vanish), widescreen text and card fixes.
- Memory: pack groups released at scene changes and trimmed under pressure (b773), large groups read in 256 KB
  blocks (b815): 0 arena refusals measured over the field-change routes.
- Fixes found by the persona4-portable fork are included (section below).
- **Prepare P4**: no new options. Use **Build EBOOT only** with **Also prepare strips and other resource packs** on
  to update a b632 installation: the static pack format changed again (b812).
- Not yet established: a complete playthrough; the issue fixes of 2026-12-09 still wait for the reporters to confirm them.

## b819-b829 (2026-12-09 - 2026-12-10)

- b829: `p4_prim_merge` and `p4_2d_fb_keep` on by default (PSP s828: -0.7 ms CPU on the Heaven run, HUD pictures the
  same). `p4_ui_native` (off, -0.45 ms in s829) waits for menus, dialogue and battle to be checked. `p4_pose_cache`
  (off): 0 differences, about 9% hits, neutral.
- b826: `p4_pose_lazy` on by default (s823: neutral on the Heaven run; 98% of deferred bone frame writes are never
  read back). `p4_fx_keys` (particle key state kept per emitter and age, -0.4 ms) and `p4_fx_tilt` (orbit emitter
  tilt kept by angle, -0.2 ms) on.
- b819-b821: still-list miss diagnostics; `p4_world_still_tol` (off, neutral in s822).
- Fix: world_direct no longer replays view-dependent guard-clipped lists after the camera or model changes.
- Clock-profiler sub-keys for world passes, skin, atomic paths, 2D and sprites (profiling builds only).

## Issue fixes (2026-12-09)

- #27, #36 (camera inside the Aiya diner wall, wall geometry in the 125_001 event): the guard-band clipper flipped the
  winding of strips restarted on an odd triangle, so back-face culling removed the wrong half; the winding is kept and
  RenderWare's back-face cull mode is honoured (`p4_cull_back 1`). Field atomics of the character class bound to a
  pack keep b818's exemption.
- #31 (game broken after PSP sleep): memory-stick file handles go stale on resume; audio, game files and the static
  pack reopen them.
- #34 (fishing bubble missing), #37 (scene transition stretched), #41 (mini-map not masked): Z stacking of the
  fishing effect, the iris transition's aspect in 16:9, the mini-map's Z-mask state.
- #39 (save menu details): 2D alpha masks that write Z or keep the failed pixels (AFAIL=KEEP) are supported.
- #40 (Social Link card): the tarot card keeps 4:3 in 16:9, and every text placed by its measured width (menus, shop,
  config, battle panels, event windows, credits) uses the drawn 16/21 glyph advance.
- #43, #46 (crash on a Social Link status, Fox and the young mother): a persona table pointer was a private NULL copy
  instead of the game's own; two more globals of the same kind fixed.

## b723-b802 (2026-12-05 - 2026-12-08)

- Junes food court event: bounding spheres doubled once per model copy are repaired (`p4_sphere_repair 2`, b700-b710):
  72.9 -> 33.7 ms. Details: [docs/sphere_repair.md](docs/sphere_repair.md).
- Field collision measured (b730-b734, [docs/collision_perf.md](docs/collision_perf.md)): the cause of the old grid's
  fall-through found; the fixed grid (`p4_col_grid 2`) stays off.
- World while moving (b740-b776, [docs/world_move.md](docs/world_move.md)): static lists not recorded while the view
  moves (`p4_sl_guard_still 3`) and a recording budget a frame: field 20 entry worst frame 274 -> 46 ms.
- Flat rendering (b760-b770, [docs/flat_render.md](docs/flat_render.md)): pack groups released at scene boundaries
  (`p4_group_scene 30`) and trimmed under pressure (`p4_static_group_trim 1536`), on by default from b773.
- Lighting (b633-b636, b777, b781, [docs/lighting.md](docs/lighting.md)): PS2 character lighting and the lit MatFX
  environment pass on the GE, on by default.
- Shadows: field shadow cameras from prepared shadow meshes (b789-b794): Junes CPU 28.4 -> 21.8 ms.
- Crashes: field 20 reload bus error (b775), a shadow notice from a step task outside the task list (b790).
- 333 MHz held and logged (b780).

## Fixes from persona4-portable (2026-12-08)

Found and fixed by MeMeNT0xMoRii in the [persona4-portable](https://github.com/MeMeNT0xMoRii/persona4-portable) fork,
largely on real PSP hardware, and adapted here (each commit names the fork). Thank you.

- Audio: a bank change paused only active voices, while keyed-off ones still played their release from the bank being
  freed; a cue asked for while its bank loads now waits briefly instead of failing.
- Disc reads, closes and handle claims share one lock; CLUT32 copies free only the palette they allocated; the arena
  refuses double frees, checks calloc overflow and searches the request's own size class before giving up.
- Dungeon footsteps fire when the animation crosses its marker frame, not only inside a one-frame window.
- The Persona reveal no longer reads unset locals; the Forecast portrait keeps its 4:3 shape.
- World strips: a long strip batch overran `kind[]`, and a stretch restarted on an odd triangle had flipped winding.
- PTank: zero-alpha particles skipped, one cos/sin per tank for a fixed rotation, runs split under 65536 vertices,
  spills freed once their list is done.
- `clip_quad_near` overran with six corners; the world direct camera key includes the projection; meshes reset the
  ambient material alpha a skin batch leaves; pack references are held only inside a frame; chkmem no longer writes
  through NULL when malloc fails; the VU scratch lanes are read as one vector.

## b818 (2026-12-09)

- Hero's room curtains (4/16 evening, field 7 room 2) lost every other triangle: the character-class back-face culling
  (`p4_cull_char`, on with lighting since b777) also culled field geometry of that class, whose strips do not keep one
  winding. New `p4_cull_char_field` (default 0): no character-class culling for atomics bound to a field pack group.
  Confirmed by `p4_cull_char 0` on the PSP (b817): the curtain is whole. b818 itself still needs a device check
  (curtain whole, characters' faces without spots). docs/visual_issues.md.

## b817 (2026-12-09)

`p4_rw_slim` completed and checked on the PSP (s817: b817, b812 windowed all-field pack, slim on, 3 windows each):

| scene | b816 CPU ms (s816) | b817 CPU ms (s817) | notes |
|---|---:|---:|---|
| Heaven 28 2 | 30.81 | 35.32 | first window 15 s after the load (not settled); exercise window 35.71 |
| f6 1 after 5 f6/f20 loads | 31.38 | 31.51 | |
| f20 1 | 35.92 | 37.04 | ship b808: 36.79 |
| Junes 9 4 | 31.60 | 31.75 | |
| corridor 6 2 moving | 31.82 (b813, s814) | 31.86 | frame 35.65 against 36.63 |

- Geometry first drawn by the fast replay goes slim too (the b816 wrapper plus `static_pack_fast_emit`); each pack
  binding looks once (`StaticPackRef.slim_tried`), so a refused geometry is not hashed every frame.
- `p4_slim_exercise N` (diagnostic): one restore every N frames by turns: `RpGeometryLock`, the body path, the whole
  group, the body path with the lock flag held a frame. Each is checked by remaking the pack key from the restored
  arrays. s817 Heaven: 3 turns, 3 checked, 0 bad; the group turn restored 42 geometries in 244 ms (worst 110 ms).
  Restores are memory-stick reads on the drawing thread: a hitch each. Play made none (s816, s817).
- Every report checks the table against the counters (slim entries a group = its pins, freed bytes, normals). s817:
  516 slims, 467 destroyed through `RpGeometryDestroy`, 44 restored, 0 lost, 0 layout refusals, 0 check failures,
  over 9 field loads. Restored arrays and the table now come from the heap, not the arena.
- `p4_group_heap_kb N` (default 0): a group block the arena cannot give, even after freeing idle groups, comes from
  the game heap while N KB stay free. Tested with every arena block above 9 KB refused (`p4_probe_bind_pose 6`, slow
  on purpose): 6 blocks, 846 KB in the heap, freed with their scene, 0 heap shortages.
- Memory, measured (memaudit, `p4_heapmap` now answered without a census build): in fields the game heap has 1.4 MB
  free inside it plus 14.5 MB never claimed. Its largest block is 14-16 MB, and it holds 1.1 MB in 4 runs of 64 KB or
  more plus 0.3 MB in smaller pieces, so slim's holes do not fragment it. The arena is the tight one: its
  largest free block is 465-545 KB on field 6 and 20, with 0 refusals. The released RenderWare memory goes back to the
  heap, which is not short; the arena never gets it. `p4_group_heap_kb` is the way to use it. The arena size stays 8 MB.
- Vertex pool (3 MB, two halves of 64,000): the peak line now counts the top (flat copies, list spills) and keeps a
  boot maximum. s817 fields: under 1,300 a frame standing, 19,896 the boot peak over the loads, 35,093 with the arena
  refusing blocks. The b772 long route reached 59,898 in a battle (fx). Kept as it is.
- p4static.rst (20.5 MB, 7,614 unique records): texture coordinates 52%, prelight 26%, indices 21%. Every field mesh
  is a strip, so indices cannot be remade from the kept triangles. Every array is on the disc verbatim (indices as
  32-bit), so a row could point into the container instead (~16 B a row).

## b815-b816 (2026-12-09)

All-field pack toward default (PSP s816, b816 on the b812 windowed all-field pack, standing, 3 windows each):

| field | ship b808 (s810ab) | all-field b813 (s814) | all-field b816 (s816) |
|---|---|---|---|
| 6/1 | 50.4 / 31.7 | 50.6 / 32.7 | 50.2 / 31.4 |
| Junes 9/4 | 34.6 / 30.7 | 34.5 / 32.6 | 33.9 / 31.6 |
| 20/1 | 50.7 / 36.8 | 50.7 / 37.6 | 50.4 / 35.9 |
| Heaven 28/2 | 34.9 / 31.5 | 34.9 / 32.1 | 34.1 / 30.8 |

(frame / CPU ms; the ship column is another build and day.) 0 arena refusals in s816 (s814: 1 at the field 6 reload).

- b815 `p4_world_fast` on by default. World direct now passes its pass keys to the fast replay (state and bits once
  per pass), checks textures against the changed-raster ring, and leaves the material key to its own 1-in-32 recheck.
  The replay queues with the deferred entries instead of flushing them first. Junes CPU over ship: +1.9 ms (b813)
  -> +0.9 ms.
- b815 `p4_group_chunk_kb 256`: a group bigger than this is read into blocks of about 256 KB (whole packets each)
  instead of one contiguous block. s814 refused a 1.4 MB group at field 6 with 785 KB the largest free block. s816:
  field 6 (1421 KB) in 6 blocks, field 20 (1667 KB) in 7, 0 refusals. Chunked groups skip the VRAM pool and the quarantine.
- b816 `p4_rw_slim` (off by default, `port/rw_slim.h`): a geometry drawn from a world packet gives up RenderWare's
  prelight colours, texture coordinates and mesh indices. The triangles move down and both blocks shrink in place.
  Collision data (triangles, positions) and normals stay. The arrays come back exactly from `p4static.rst`, written
  by `tools/psp_static_pack.py` with the pack and checked against the packet's key. That happens before a lock
  (`RpGeometryLock` replaced), before any non-pack draw (atomic body, camera textures, shadows), and when a group
  backing them is forced out. Releases skip such groups (pins). `RpGeometryDestroy` (`func_003c2a80`) forgets the
  entry. s816: 37 geometries slim at field 6 (83 KB), 33 at field 20 (241 KB), 54 at Heaven (181 KB), 86 at Junes;
  0 restores, 0 lost, 0 layout refusals, no crash across 5 field changes. The memory is game heap (not the arena),
  where 3-4.6 MB stayed free. Offline check: 290 of 290 F009 records rebuild their keys.

## b812-b813 (2026-12-09)

World packets standing cost found with GE frame dumps (Junes, Heaven; packets against RenderWare lists in the same boot):

- Not the UVs or texture state: both paths use s16 UVs with TexScale/Offset and REPEAT, 120 texture switches and ~274
  TFLUSHes each; a texture-cache model gave the packets fewer misses.
- Junes: the packets sent 10,666 PRIMs and 212k vertices where the RW lists sent 952 and 179k for the same triangles
  (each 8-triangle run its own strip and PRIM). b812 packs a world mesh as one strip (RenderWare's own strip when it
  still holds the same triangles) and keeps a box per 8 triangles as a window of it (2 shared vertices, even start);
  the mesh list draws the strip in one PRIM and the run walker joins consecutive drawn windows (and list runs) into
  one PRIM. All-field pack 156.4 -> 143.8 MB (world vertices 5.15M -> 4.42M); old packs still load.
- Heaven: alpha-tested fog planes drew both alpha passes (+815k fragments) because `draw_vertex_alpha` refused the
  packets' 4444/5650 vertices and so never used their known alpha bounds; RW lists (8888) took the one-pass rule.
  b813 uses known bounds whatever the colour format.
- The b811 fast replay also checks the render-state key now.
- PSP, b813, all-field windowed pack, GE world time packets vs RW lists: Junes 15.1 vs 15.7 ms (b811: 20.6 vs 15.7),
  Heaven 15.8 vs 16.9 ms (b812: 20.8); frame Junes 35.0 vs 34.4 ms, Heaven 34.8 vs 35.1 ms (b812 Heaven 50.7).
  Pictures match the RW lists.

## b811 (2026-12-09)

- `p4_world_fast` (off by default, experiment): a world packet that crosses the guard band and whose last draw replayed
  its kept copy with world-still lists is replayed straight from the field's direct path while the camera key, the
  model matrix and the kept lists are unchanged. It skips `static_pack_try`'s group service, binding, material checks,
  guard matrix, box verdict, still-key compare and state keys. No new memory: the same copies and lists, patched per
  frame slot only where words differ. Any drop or store of a kept copy or still list re-checks every entry. PSP
  (all-field pack, standing): Junes CPU 38.8 -> 37.1 ms, Heaven 34.5 -> 33.6..33.9 ms, corridor moving unchanged.
  The frame stays at 50 ms: the GE is the limit (below).
- Measured (s811): with the all-field pack the Junes world geometry costs the GE 20.6 ms against 15.7 ms for the same
  atomics as RenderWare static lists (`p4_exp_no_world` in the same boot). The difference is in texturing: textures
  off 14.2 vs 13.2 ms; a fixed mip level or point sampling leaves it at +5 ms.
- The memory census site table (24 KB) moved from .bss to the heap with the block table; .bss had run into the PS2
  data image at 0x759A00. 23 KB free now.

## b808 (2026-12-08)

- Filtered mip levels for indexed textures (`p4_mip_filter`, on by default, 0 = old point decimation). A level's texel
  was the top-left texel of its block, so thin dark lines such as the hallway floor planks vanished past a few metres
  and a strip of worse floor followed the camera at the level 0/1 boundary. Each texel is now the palette entry nearest
  the 2x2 block's average colour, taken only from entries level 0 uses that have the block's alpha. A block with mixed
  alpha keeps its corner texel, so cutouts are unchanged. Each level is built in place from the level above. No
  allocation (b804 took 64 KB per raster and was reverted), same mip memory, nothing per frame; the global LOD bias is
  unchanged. Load-time cost on the PSP (b808, hallway to classroom and back): 1.71 s of swizzle, 0.45 s with point
  decimation (b806's search 2.4 s). The user checked the hallway floor on b807, which builds the same levels.

## b803 (2026-12-08)

- Issue #48 (b632: the "!" over social-link NPCs such as Yosuke and Kanji floated in empty space): the game places the
  bubble once, at actor init, from the NPC's head bone. Since b278 an undrawn tick skipped writing the model's root
  frame (`p4_skip_model_lite` bit 1), so an NPC whose ticks so far were all undrawn still had its root at the origin,
  and the head came out in model space (about 182 units above the room origin). The undrawn tick now skips the root
  frame and the attached models only when the frame already holds that matrix (`p4_root_lite`, port/rwsky.c). A model
  that moved or was never placed is written as in retail. PSP (b802, classroom building 2F): the bubble is placed at
  1865 185 20 over the NPC at 1864 2 21 and shows above Yosuke.

## b722 (2026-12-05)

- Issue #38, finding the consumer. Once a frame passes 3/4 of the display list, the rest of it is recorded: each draw's
  key, geometry, texture name, vertices, triangles, meshes, materials, mesh draws, words (GE commands, data in the
  list, blocks in the vertex pool), camera, RTT target, OT node and prepared-list paths. Refusals are kept with their
  limit and reason. One report goes to the log (so to `p4crash.txt` too) and to `p4list.txt`: frame, tick, frameskip,
  field, encounter, heap and pool. At most 4 reports a boot, fixed buffers, release builds too. Frames below 3/4 only
  pay one compare a draw (the frame's 8 largest operations).
- Batched capsule shadows, the late translucent pass and camera clears start their own entries (`shadow`, `late`).
  In PPSSPP battles the capsule shadows are the largest consumer: 16-20 K words a frame, mostly vertex data, which b721
  had booked as `3d`. Details: [docs/display_list.md](docs/display_list.md#the-detailed-report-b722-release-builds-too).

## b721 (2026-12-05)

- Issue #38 (b632: the battle menu flashed in Kanji's Sauna, then a crash): the frame display list ran 101 words past
  its end and overwrote a model's frame pointer with a GE word. The crash was `p4r_003e99a0` under
  `mdlSyncAtomicMatFx`, BadVAddr `3d0289f7`, a VIEWD command. The list is now bounded at every writer.
  3D stops 16 K words before the end, so the 2D drawn after the scene always fits. World sectors are now checked (they
  never were). `wd_flush` checks each entry. A `sceGuGetMemory` block past the 3D limit comes from the frame's vertex
  pool, and the static world returns the unused end of its worst-case cut lists. The log splits the peak frame by
  kind (3d, world, 2d, im3d, fx, env), and counts refusals, pool blocks and overruns. Why that frame needed 127 K words
  is not found in PPSSPP (the same arena peaks at 31-47 K): the next device log names it. Details:
  [docs/display_list.md](docs/display_list.md).
- `p4_exp_list_cap` (profiling builds): the list limits as if the list were smaller, to run them in PPSSPP.
- `tools/psp_run.py` copies a build file whenever its time differs, not only when it is newer: going back to an older
  build for an A/B kept the newer `p4data.hwdbg.bin` (same size), and the older EBOOT then died at boot.

## b636 (2026-12-04)

- White and dark triangles on the tank battle's floor with `p4_light_char` (user's screenshot): the cull class of the
  last atomic leaked into the Im3D, particle-tank and cloud draws after it, so with character culling on every other
  triangle of the arena's fog was culled. Those draws now cull by no atomic class (`cull_atomic_flags` -1). Details:
  [docs/lighting.md](docs/lighting.md#face-spots-b633-with-p4_light_char-fixed-in-b634).

## b635 (2026-12-04)

- Battles with `p4_light_char`: the party's TV glasses are MatFX env maps inside the skinned characters, which sent
  every lit party member to CPU skinning (256 atomics, 466,944 vertices a 256-frame window in the tank battle).
  `p4_matfx_env_ge_lit` (1, acts only with `p4_light_char`) keeps them on the GE: the env pass is drawn with the base
  pass's lights, sharing the lit stream's s8 normals.
- Found: since b398 a GE-skinned env batch whose original was freed for its weight groups drew no env pass at all
  (the glasses' reflection missing in b632). `p4_matfx_env_grp` (-1: follows `p4_light_char`) draws it from the
  groups.
- Battle lights: light C present in many sets, taken by `p4_light_world`; none dropped. Details: [docs/lighting.md](docs/lighting.md#battles-b635-ppsspp).

## b634 (2026-12-04)

- Face spots with `p4_light_char` (grey and dark patches on Chie's and Yukiko's faces): the characters' skin is
  double-sided by duplicated, flipped triangles, which needs RenderWare's back-face culling. `p4_cull_char` (-1: follows
  `p4_light_char`, so off by default) culls the 0x77 class (textured, lit, no prelight) when RenderWare asks. Not the
  GE skin path, weights or colour (checked by switching each at run time). The umbrella canopy now draws one side, as on
  the PS2. Details: [docs/lighting.md](docs/lighting.md#face-spots-b633-with-p4_light_char-fixed-in-b634).
- `p4_probe_light` 3 (4 resets): also the normals of every lit mesh and the vertices of face, eye, mouth and hair meshes.

## b633 (2026-12-04)

Character lighting and the umbrella (issues #4, #32). Details and evidence: [docs/lighting.md](docs/lighting.md).

- The PS2's light equation for unprelit lit geometry reconstructed from a PCSX2 savestate and the GS dump of the same
  moment: the characters' vertex colours (0x41, 0x3a, 0x35) to 0x80 follow from the field's light resource and ka = kd = 0.7
  exactly.
- `p4_light_char` (off): textured lit geometry without prelight (flags 0x77: characters, held props, the umbrella canopy) is
  lit on the GE instead of drawn at full brightness; its MatFX env pass takes the lit colour.
- `p4_light_world` (off): the lights of the world being rendered (RenderWare's curWorld), ambient and up to two
  directional lights, so battles get light C and each pass its own set; b632 read lights A and B by their globals.
- Issue #32: the canopy's alpha already matched the PS2; it looked opaque because it was unlit. With `p4_light_char` it is
  grey and see-through in PPSSPP.
- Measured on the PS2, not changed yet: prelight in lit pipelines is not doubled there; the light is clamped before the
  material colour.
- Diagnostic `p4_probe_light` (lights per change, lit geometry with materials and env coefficients); tools
  `ps2_state_lights.py`, `gs_colours.py`; `psp_run.py` takes `P4_DIST` (run a build folder without touching
  `build/psp_dist`).
- .bss: `dma_sink` (16 KB) moved into the image's VU block.
- Not yet measured on the PSP: both switches stay off until a device session.
## b711-b718, branch perf-alpha-pack (2026-12-04)

Root cause at its source, a GE execution-time instrument, stability checks. Details: [docs/sphere_repair.md](docs/sphere_repair.md),
[docs/ge_prof.md](docs/ge_prof.md).

- `p4_sphere_double` (off): the port's own `mdlDoubleAtomicEntryW` doubles a shared geometry's radius once instead of
  once per model copy. PSP, event 164: 33.62 ms alone, the same as the repair; Heaven, Junes West Entrance and the tank
  battle the same within a boot's noise. Recommended with `p4_sphere_repair 1` after the merge. Not the default yet:
  the visual check covers three scenes.
- `p4_sphere_repair 2` stays the default. Its rule also shrinks single-copy models with loose disc spheres: 801 of
  28,033 one-target geometries; one is seen in the event (a 3-vertex geometry, `game x1`). Every repair now logs
  whether the game doubled the geometry.
- `p4_ge_prof` (off): the GE's own time per frame from a SIGNAL at the end of each released list. It includes every
  CALLed list (static lists, world and clump direct, packs, skin, env). Mode 2 splits it by kind. PSP: the GE is busy
  21.6-30.3 ms a frame in the four scenes, all of it while the CPU works: every scene is CPU-bound.
- world_direct's sphere refresh only while the atomic still holds the learned geometry.
- Memory pressure (`pressure.sh`): b711 crashed entering field 63 (main camera overwritten). b710, b712, b713 and b714
  did not, and b714 showed the sphere table untouched by others: a layout-sensitive fault, not found. b715 keeps no table
  while `p4_sphere_double` is 0.
- Tools: `psp_probe_ab.py` accepts the new controls; `psp_stress.py --set`.
- b718: PGO profile retrained (b716 training build). b711-b715 had lost it: the `prof_begin` hook left 728 functions
  without counters, 1-1.8 ms slower than b710. b718 against b710 on the same path: Heaven -1.5 to -2.4 ms, Junes -1.0,
  tank battle -1.1. `pressure.sh` passed.

## b700-b710, branch perf-alpha-pack (2026-12-04)

The Junes food court dialogue (event 164, 04/17) from 13-14 FPS to the 30 FPS cap. Details: [docs/sphere_repair.md](docs/sphere_repair.md).

- **Cause:** the game's `mdlDoubleAtomicEntryW` doubles a shared geometry's bounding-sphere radius once per copy of a
  model: 27 chairs ended with a radius of 7.7e9 (57.57 on the disc). Never inside the guard band, every copy went
  through the CPU guard path and RenderWare's body, its static list refused each frame.
- `p4_sphere_repair` 1 (b703-b705, on): an absurd radius (>= 1e6) becomes the farthest vertex from the centre; the
  atomics' own copies are refreshed (interpolator flag 2). Event 73.5 -> 33.4-34.1 ms (CPU 73.4 -> 28.5), profiled cycles
  27.7 M -> 10.3 M, i-cache misses 67.5 k -> 24.4 k, d-cache misses 73.5 k -> 32.9 k. Heaven, Junes West Entrance and the
  tank battle unchanged (no repair fires there).
- `p4_sphere_repair` 2 (b707; default from b710, measured on b709-b710): any radius beyond two doublings gets one copy's radius.
- `p4_sphere_cull` (b706, off): unskinned atomics wholly off the screen by their true sphere are not drawn (the event
  draws 317 of 812 3D draws off the screen).
- Diagnostics: `p4_guard_trace_nv`, `sphere loose` census lines; `tools/psp_sphere_census.py`.

## b632 pre-release (2026-12-03)

Everything since the b529 pre-release (b530-b632, sections below). Host validation: [docs/build_validation_b632.md](docs/build_validation_b632.md).

- Speed, real PSP at 333 MHz, profiling builds: tank battle (arena F240) 49.0 ms a frame at b554 -> 34.4 ms at b632 (separate sessions); Junes 38.1 -> 36.8 ms (b586 -> b590) and CPU -0.8 ms (b621). Main steps: world packets kept and checked on the VFPU (b558-b597), the MatFX environment pass on the VFPU and then as a recorded GE list (b593, b616), whole clumps through learned entries (b617-b632), bone blocks (b570).
- Memory: RenderWare's resource arena 3,584 -> 16 KB until first used (b587), memory given back after a pressure load (b572-b583), CPU skinning without its own 192 KB reserve (b565).
- Fixes: issue #28, NPCs left in the A-pose after a long session (b564: skin builds refused with the arena full, lazy bone frames copied by clones); issue #26, downloads failing on certificate checks retry with Windows `curl.exe`; the RenderWare arena's "no memory" fallback (b599); the clump path thrashing when a frame has more atomics than its table (b632).
- Resource packs: `p4static.bin` is now required beside the EBOOT (b530), and the strip, CLUT, static and sprite pack formats changed since b529. **Prepare P4**: in **Build EBOOT only** mode a new box, **Also prepare strips and other resource packs** (on by default), installs those packs without touching audio and video, so a b529 installation can be updated by copying the new `P4` files over it. Off (CLI `--no-packs`): only `EBOOT.PBP`, `p4data.bin` and `p4str.bin`.
- Not yet established: a complete playthrough; the b632 XMB EBOOT made by the utility was not run on a PSP in the release session (profiling builds of b632 were).

## b605-b632 (2026-12-03)

CPU frame work on the PSP, an eDRAM follow-up and a profile-guided build; an independent audit of the code before commit.
Details: [docs/cpu_frame_b616.md](docs/cpu_frame_b616.md), [docs/pgo.md](docs/pgo.md),
[docs/vram_edram.md](docs/vram_edram.md#b605-b627-spans-textures-skin-streams-camera-textures-vram_spanh-all-off).

- **Tank battle 41.4 -> 34.1 ms** (24 -> 29 FPS; b621, same boot, the new switches off against on), on by default:
  `p4_env_list` 3 (b616: MatFX env-mapped rigid atomics from a static list, the env pass as a recorded list with the GE's
  environment mapping: -4.1 ms), `p4_clump_direct` 1 (b617-b621: whole clumps through world_direct's learned entries:
  -1.3 ms), `p4_skin_sane_vfpu` 1 (b619: the bone sanity test on the VFPU: -0.5 ms), `p4_static_slotless` 1 (b619: a list
  refused for uncached meshes is not split at once). Heaven CPU -1.7 ms (held at 30 FPS), Junes CPU -0.8 ms (GE-bound).
  Pictures compared with the animation frozen and the grain phase matched: no difference outside the noise.
- Fix (b621): b617-b619's clump path wrote GE words on skipped ticks.
- Fix (b632): with more clump atomics a frame than its 256 slots (warp-entered field 63: ~970) the clump path evicted every entry and cost 29 ms; it now steps aside for 128 frames when a frame evicts more than 32. Field 63 198.6 / 197.6 ms on / off, tank battle 34.4 / 37.3.
- b593 -> b600 (switches off) +1.3 ms reproduced in fresh boots; most likely code layout ([docs/pgo.md](docs/pgo.md#code-layout-as-a-source-of-build-to-build-differences)).
- `P4_PGO=gen / use` (b606-b628, off unless asked for): rwsky.c built from a PSP execution profile, the hot code grouped by
  the linker script (b627). Tank battle 35.04 -> 33.85 ms, Junes CPU 33.7 -> 32.3 ms. HI16/LO16 pairs kept together and
  checked (`tools/psp_reloc_pairs.py`; b614 hung at boot without it). A release needs its own profile (b629 `--release`).
- eDRAM (all off): `p4_vram_tex` with the copy's address in the texels' head (b618: textures no longer cost 1.4 ms),
  `p4_vram_skin`, `p4_vram_lists`, `p4_vram_rtt` (b625), copies dropped after sleep (b623). PSP b626, Junes: up to -1.1 ms
  frame, -2.7 ms CPU; the GE does not get faster. Kept off.
- `p4_world_learn_out` stays off (tank -0.2 / +0.2 ms).
- Audit fixes (b627): dangling CALLs into a freed eDRAM copy, skin copies kept after their switch, a double group upload,
  env list keys and its biased depth write, list-room checks, the PGO profile copied into the source folder.
- `tools/psp_scene.py` reads the request's arguments back before it pokes the trigger (b613 loaded room 0 for room 4).
- .bss: 512 + 768 + 2048 bytes of diagnostics moved to the heap (b623, b625); 10 + 3.6 KB of world clip scratch (b605, b613).

## b598-b604 (2026-12-02)

eDRAM investigation, guard follow-up, arena and feedback checks on the PSP. Details: [docs/vram_edram.md](docs/vram_edram.md),
[docs/guard_offline.md](docs/guard_offline.md#b598-b600-moving-camera-and-the-b593-difference).

- The console's eDRAM is 4 MB and the upper 2 MB works for vertices, indices, textures and CALLed lists (standalone test). Standalone bus test: 468 ns a CPU cache line with the GE drawing from RAM, 172 ns from eDRAM or GE idle.
- b601 `p4_vram_pool` (experiment, off): static pack groups in the upper eDRAM. Tank battle: no gain outside noise (the GE reads only ~104 KB of static packs a frame there); stall a miss 86 -> 84.5 cycles. Needs `tools/edram/edk.prx` first; standard 2 MB layout otherwise.
- b604 `p4_ge_dump_now` (poke) and `tools/ge_traffic.py`: vertex, index and list bytes a frame by class from a GE dump.
- Fix (b599-b600): the RenderWare arena's "no memory" fallback could never run, because the game's allocator asserts and writes to address 0 when it has no memory. The wrapper checks for room first. PSP (`p4_rw_res_probe`): refused growth, growth 16 -> 3,584 KB and a repeated request all work.
- b598: b561's run classification moved to a cold function; the world packet checks (codes, boxes, written-back vertices) run with a moving camera without a dangerous difference.
- The on-demand feedback copy and full-size camera textures (`p4_feedback_half` 0, `p4_rtt_scale` 1) work in Junes and the tank battle.

## b595-b597 (2026-12-02)

PSP validation of b594's world packet switches ([docs/guard_offline.md](docs/guard_offline.md#b595-b597-psp-validation)).

- b597: `p4_world_codes` and `p4_world_box_vfpu` on by default. Tank battle, b593 against b597 in the same kind of boot, 3 arms each: 44.32 -> 41.98 ms. Within b596: codes -1.87, boxes -1.99, both -3.05 ms. Device checks: 0 differences in codes, boxes and written-back vertices (tank battle and battle 512).
- Kept off, switches kept: `p4_world_gnear` (no effect), `p4_world_wb` (-0.1 ms, within noise).
- b595: `p4_world_clip_stats` shows the cache writeback apart; `p4_world_wb` 2 compares RAM with the cache before the draw words are written, 3 is that check's own negative test.
- Release b597 boots on the PSP and reaches Heaven. The `psp_link.py` build is linked and free of self-calls, not booted: PSPLink's `ldstart` refuses a fixed-address ELF (0x80020148).

## b594 (2026-12-02)

World packet guard work, all switches off until measured on the PSP (the PSPLink link was down); link fix.

- **Fix, `tools/psp_link.py`**: since the b587 wraps it resolved `func_003e22c0` and `func_003e1ff0` to their own `__wrap_` functions (matched by address), so the engine start jumped to itself. It also wrote those aliases into `build/psp/symbols.ld`, which the release build links: a release made after a psp_link run hung too. No such build was shipped or run (b593's builds are right). Wrappers no longer count as the function; debug, release and psp_link ELFs checked by disassembly.
- `p4_world_codes`: a crossing run's outcodes packed by the VFPU into one word a vertex; a triangle outside one plane is skipped also with a corner behind near. Replay of the recorded battle 512 camera (`tools/guard_rules.py`, 600 frames): triangles cut on the CPU 88.2 -> 6.4 a frame, 0 visible triangles skipped, 0 unsafe ones sent to the GE.
- `p4_world_box_vfpu` (run boxes on the VFPU), `p4_world_gnear` (the GE clips near: no effect in that replay), `p4_world_wb` (one cache writeback a packet). Modes 2 of the first two check against the FPU. [docs/guard_offline.md](docs/guard_offline.md#b594-packed-outcodes-vfpu-boxes-near-rule-replay-only-psp-ab-pending)

## b584-b593 (2026-12-01 - 2026-12-02)

Memory audit and its first results ([docs/memory_audit_b585.md](docs/memory_audit_b585.md)); real PSP.

- b587: RenderWare's resource arena 3,584 -> 16 KB (0 entry requests since boot in movie, fields, battle, menu; grows on the first one). The 1 MB RAM copy of the screen is allocated only when `p4_feedback_half` is 0. Heap used at Junes 29.3 -> 24.7 MB.
- b588-b590: `slaudit` census; a newly recorded static list serves the next instances in the same frame, no list per copy. Junes static lists 1,190 -> 301 KB, worst recording frame 276 -> 156 ms. b586 against b590 in one session: Junes 38.1 -> 36.8 ms, tank battle 46.8 -> 46.3 ms.
- b593 `p4_matfx_env_vfpu` 1: the environment-map pass of rigid models on the VFPU. Tank battle 46.3 -> 44.1 ms, picture the same.
- Tested and removed: that pass on the GE (b591): the camera matrix is not a pure rotation, all draws refused, +0.7 ms.
- Corrected: the 1.4-1.8 MB "`_rwSList`" rows of the audit are RtAnim animation keys.

## b572-b583 (2026-11-30 - 2026-12-01)

Memory recovery after a pressure load ([docs/psp_ab_b566_b571.md](docs/psp_ab_b566_b571.md), "Memory recovery").

- b572-b576: mesh-cache trim (`p4_cache_trim`), swizzle / clut32 copy / static-group / far stand-in retries after refusals; per-OT-command profiler rows (`hwotsec`).
- b577-b581: `p4_arena_sites` census; `p4_wd_trim` frees idle world-direct lists (arena flat over battle trips); a world packet wins the pack lookup; `p4_static_split_retry`.
- b582 `p4_anim_tracks_retry`: a refused animation-track build is tried again (it never was while the animation played).
- b583 `p4_pressure_flush`: once memory pressure is over, every cache and the static groups are released once and rebuilt. PSP, Junes released after a pressure load: 51-54 ms -> 40.6-42.2 ms a frame (reload 38.9). The leftover slowdown was GE memory traffic from caches built in their fallback shape (`p4_exp_scissor` 1 removed 9 of its 11.7 ms).

## b570-b571 (2026-11-30)

PSP A/B of b566-b569 (3 interleaved rounds, overlay FPS read during each arm): [docs/psp_ab_b566_b571.md](docs/psp_ab_b566_b571.md).

- `p4_bone_blocks` on (b570): tank battle 44.03 -> 43.64 ms a frame, Heaven field CPU -0.28 ms, profiled F240 battle -0.45 ms, Junes 0; picture the same, ~25 KB less heap.
- Confirmed on the device, kept on: `p4_capsule_arc` (off: +0.22 ms), `p4_capsule_vfpu` (off: +0.31 ms).
- Kept off, switches kept: `p4_capsule_atest` (no gain, +0.03 ms); `p4_capsule_ellipse` (-0.66 ms), `p4_capsule_max` 7/12/16 (-1.77/-1.73/-1.59 ms, 23 -> 24 FPS), `p4_shadow_silhouette` 3 (-0.32 ms, +280 KB): shadow look changes, waiting for the user's review of the mask screenshots.
- b564/b565 on the device: a scene loaded with the arena refusing blocks over 9 KB draws every character posed on the CPU (0 bind-pose, 0 unskinned draws); no lazy frame lost over ~50 scene changes. Open: after the pressure ends, memory is not given back (arena +2 MB, heap -2 MB, mesh cache 1.56 MB) and an unlearned world packet stays on RenderWare's body: 52 ms against 36.5 ms fresh at Junes, a reload does not recover it.
- b571: `hwtask` and `hwot` rows add memory stall, i-cache and d-cache misses (profiling builds). Tank battle: stall 48% of the frame; OT 0x05 (arena buckets) 12.0 ms, 0x109 (party and enemy clumps) 8.6 ms with 11,500 i-misses, 0x1c (draw-state update, shadows) 6.6 ms, linkOt 3.1 ms.

## b569 (2026-11-30)

Experiments, all off by default; PSP A/B in `tools/psp_b569_ab.sh` (timeline first, then interleaved arms against the b568 paths). PPSSPP: pictures and counts only. Details: [docs/dissidia_012_render.md](docs/dissidia_012_render.md), "b569 experiments".

- `p4_bone_blocks`: a skin list keeps one CALLable block per distinct bone; each slot is BONE_MATRIX_NUMBER + BASE + CALL. PPSSPP: bone blocks written per 256 frames 96,512 -> 53,248 (battle), 165,632 -> 68,608 (Heaven); characters unchanged.
- `p4_capsule_ellipse`: capsule-shadow pieces as a prebuilt s16 disc placed by the GE (model matrix per piece) instead of CPU-built fans; ellipses, not capsules.
- `p4_capsule_max` N: a skinned rig's N most important pieces only (footprint, feet favoured); rigs are now stored most important first (the mask is a union: same picture).
- `tools/psp_probe_ab.py` knows the b568-b569 controls (b568's script would have stopped at `p4_capsule_atest`); `tools/psp_b568_ab.sh` replaced by `tools/psp_b569_ab.sh`.

## b568 (2026-11-30)

- Dissidia 012 follow-up ([docs/dissidia_012_render.md](docs/dissidia_012_render.md), "Follow-up"): state categories, bone blocks, world culling, morphing, scheduling, depth-as-CLUT and Dissidia's shadow caster (7 ellipsoid stencil volumes a character) compared with the port. PPSSPP counts only; no PSP this session.
- `p4_capsule_atest` (experiment, off): alpha test on the projected capsule-shadow quad, so empty mask texels are not blended. Same picture in PPSSPP; PSP A/B in `tools/psp_b568_ab.sh` (with a `p4_timeline` arm).
- Census lines: `skin list bone blocks` (bone blocks rewritten by skin-list replays vs distinct bones: about 2:1 in battle and Heaven) and `morph per 256 frames` (atomics whose geometry has several morph targets; every path draws target 0).

## b567 (2026-11-30)

- `p4_capsule_vfpu 1`: a capsule piece's arithmetic in one VFPU block (pose x shear, both endpoints, the scale); rigid pieces too; the sanity test by the bits. PPSSPP: endpoints within 0.00018 world units of the scalar path, every matrix aligned. `p4_shadow_silhouette 3` (experiment, off): a shadow mesh built once per skinned geometry, one weight a vertex, at most 24 bones, drawn rigidly per bone group. Walk timing (world spheres, frustum tests) with `p4_capsule_stats` in profiling builds. PSP A/B of every arm: `tools/psp_shadow_ab.sh`. [docs/draw_state.md](docs/draw_state.md#b566-b567-capsule-arithmetic-the-walk-a-shadow-mesh-ppsspp-checks-psp-ab-pending)

## b566 (2026-11-30)

- Capsule shadows, which parts use the VFPU: none. The compiled capsule code (`capsule_shadow_body`, `capsule_shadow_rigid`, `capsule_render`, `capsule_scale`) has 0 VFPU and ~1,000 scalar FPU instructions: every endpoint transform (pose, model, shear), the scale's square root, the bounds and the fan fill. By b552's PSP breakdown (7 shadows, 356 capsules: pass 2.44 ms = capsule work 0.65, render 1.27 of which fans 0.68, RenderWare walk ~0.52), the fill is the largest part the CPU computes, and its compiled loop runs a dependent `mul/add/c.le.s/bc1t` chain per vertex (the arc test b550 named as its cost).
- `p4_capsule_arc 1`: the fan's arc is found once per capsule (the nearest of the 16 directions by 4 compares, the two boundary directions by the original test) and the rim written without a branch: 19 instructions a vertex, no FPU compare. Every decision is the original's: host test over 10^6 directions and the boundary angles 0 differing; in game (`p4_capsule_arc_check 1`, profiling builds), 5.1 M decisions, 0 differing. PPSSPP shows no time difference either way (its JIT); **PSP A/B pending**, `p4_capsule_arc 0` is the b548 loop. The `capsule counts` line shows `arc`.

## b565 (2026-11-30)

- CPU skinning census (`skin cpu:` line): whole atomics skinned on the CPU, by why the GE path did not take them (GE off, env, more than 256 bones, no cache slot, more than 32 K vertices, no scratch, failed build, radius, guard), and batches of GE-skinned atomics sent to the CPU (guard band, parked bone, all parked). PPSSPP, Margaret dialogue, Margaret battle and the 12-warp field stress run (field 63: 181 models): 0 everywhere. CPU skinning is left only for what the GE cannot do or for failures: a batch crossing the guard band (the CPU cuts it), a batch with some parked or NaN bones (the CPU drops those triangles), a lit skinned atomic with a MatFX env map (the GE env pass needs an unlit stream, b359), and refused cache memory.
- A batch whose every palette bone is parked is skipped instead of skinned on the CPU only to drop every triangle (b529: whole hidden party members, 73-161 bones, every frame). `p4_probe_bind_pose 7` parks every bone: 3,061 and 2,778 batches a window skipped, the characters gone as before. Batches whose original was freed (`p4_skin_drop_original`) were already skipped.
- The CPU path keeps no memory of its own: b564's 192 KB reserve is gone; positions and normals are borrowed from the top of the frame's vertex pool half and given back after the atomic is drawn (arena after the Margaret route: 5,639 KB used, against 5,847 KB in b564). Probe 6 (every GE build refused): every character skinned on the CPU, posed, 0 unskinned draws, pool peak 36,974 of 64,000.
- Not done: a GE fallback built each frame in temporary buffers. A GE skin build costs ~25 ms on average in PPSSPP (31 ms for a 1,200-vertex character, `SKINC`), a CPU skin of a character ~1.8 ms on the PSP (b541): rebuilding it each frame would cost more than the CPU path it replaces.

## b564 (2026-11-30)

- Issue #28 (b529, PSP: an NPC stuck in its A-pose after a long session). A mechanism that draws exactly that, reproduced in PPSSPP: with the cache arena full (b529's log: largest free 9 KB), a new model's GE skin build is refused and its failure cached for as long as the model is drawn; the CPU fallback's 768 KB buffer came from the same arena, was refused too, and the bind-pose vertices were drawn. `p4_probe_bind_pose 6` (arena refuses blocks over 9 KB) put every model loaded after it in an A-pose. Fix: the CPU skin buffer is reserved at boot (8192 vertices, 192 KB of the arena, grown for larger geometry) and a failed GE build is retried every 256 frames. Same probe after the fix: no unskinned draw, the models posed on the CPU, back on the GE once the arena had room. Not yet confirmed as the reporter's cause.
- Lazy bone frames and clones (b473's `p4_frame_lazy`): RenderWare's frame clone (`_rwFrameCloneAndLinkClones`, 0x3E90F0, under `RpClumpClone` and `RwFrameCloneHierarchy`) copies each frame's private flags and modelling matrix, so a clone of an animated model got stale bone frames (for a model nobody had read, its pose at load: the bind pose) and a lazy flag no hierarchy would ever clear. Found by `tools/psp_stress.py` (poisoned frees, 12 field warps): 18 lazy frames lost a window, all of clones ("unknown"), and whole skeletons NaN right after a warp. The clone now writes the source tree's lazy frames first: same stress run, lost 0, cloned frames written 234-324 a window on the fields that clone, no NaN skeleton, no crash.
- Diagnostics, rate-limited: `bind pose:` lines for a drawn skeleton whose bones are all one matrix and for a skinned atomic drawn unskinned; `bones out:` names the model, hierarchy, animation and source (pose, skinToBone or product) of bones past 1e7 (parked by the game) or NaN/Inf, counted apart (`nan/inf`); `lazy frame lost:` names the reader, the root, the frame's flags and the case (root moved, destroyed, unknown; and a recently updated hierarchy holding it). The skin report adds bind-pose draws, unskinned draws and failed / retried GE builds. b529's ~795,000 bones out came in two bursts, both in `dng_afterBattle` / `party_end_gather` (the party hidden into the leader): parked bones, by the context; the next log will tell.
- An empty `NOLAZY` file next to the EBOOT turns off the lazy bone frames (`p4_frame_lazy` 0, as before b473) for a device A/B; checked in PPSSPP: 0 frames deferred. With every lazy read lost on purpose (probe 5) the characters still pose normally: lost lazy frames do not make an A-pose. The hierarchy destroy hook also forgets its `hanim_age` entry. `p4_probe_bind_pose` (profiling builds) 1-6 breaks one thing at a time to check each log; all six checked in PPSSPP.

## b560-b561 (2026-11-30)

- `p4_world_raw_vfpu` on: a crossing world run's position loop on the VFPU (as `guard_vfpu`); check mode: 0 differences in 336,812 vertices. PSP, tank battle: 47.84 -> 47.15 ms a tick. `p4_world_clip_stats` splits the crossing runs (positions 1.65 ms, classification 0.41, CPU cut 1.13 a frame).
- The hitch log is off by default (`p4_hitch_ms` 0; 50 to log): over PSPLink it cost 21.0 -> 15.2 FPS on screen in a battle. Note: `hwperf` counts undrawn frameskip ticks too; compare builds by the FPS overlay. [docs/guard_offline.md](docs/guard_offline.md#b560-b561-crossing-runs-split-vfpu-positions-psp)

## b554-b559 (2026-11-29)

- `p4_world_keep` on (b558): a world packet crossing the guard band records its state and material words once and patches only its per-frame run-list CALLs (three copies). PSP, tank battle (arena F240): 49.00 -> 48.17 ms a frame, picture the same.
- Diagnostics: `sp_why` reason codes in `world direct top` (b554); the four large "fallback" pieces of b553 are the party's skinned bodies. `p4_world_learn_out` (b555, off: no measured case). Measured and removed: group boxes over runs (`p4_world_groups`, b558: no gain). The capsule shadows are the only character shadows in battle and are visible (b557 screenshots). [docs/guard_offline.md](docs/guard_offline.md#b554-b559-renderware-fallbacks-recorded-crossing-packets-group-boxes-psp), [docs/draw_state.md](docs/draw_state.md#b557-is-the-capsule-shadow-pass-the-only-character-shadow-in-battle)

## Pack pipeline (2026-11-29)

- `tools/psp_static_pack.py` builds the battle arenas F222 and F240-F247 as world packets (runs of 8) by default (`BATTLE_WORLD`; `--world-path` replaces the list, `--no-battle-world` drops it). The default build is byte-identical to the `f2w8.bin` test pack the PSP ran from b538 to b557 (104,343,568 bytes, 18,772 entries).

## b553 (2026-11-29)

- `p4_world_prof` (diagnostic, default 0): a world packet's per-frame phases on the direct path, and why geometry takes RenderWare's body (`world direct top ... pack N`). PSP, tank battle with runs of 8: run lists 4.1-5.8 ms a frame (crossing runs ~65%), state and per-mesh words ~1.3 ms rebuilt every frame, RenderWare body 3.5 ms for arena pieces the direct path never learns. [docs/guard_offline.md](docs/guard_offline.md#b553-what-a-world-packet-costs-per-frame-psp-before-changing-it)
- `tools/psp_static_pack.py --run` defaults to 8 triangles a world batch (b538's best: 48.6 ms against 53.8 for 16 and 59.8 for 32).

## b547-b552 (2026-11-29)

- Capsule shadows (PSP, Heaven battles): rigid-piece bounds in a 256-entry hashed table (`p4_capsule_rigid_cache`, b551). The old 32-entry cache thrashed with more rigid pieces than that (tank Shadow: 73 a frame) and rebuilt every bound over all its vertices every frame: 51.0 -> 49.4 ms a frame. Mask fans without vertex colour, 12-byte float vertices (`p4_capsule_vfmt 1`, b548): -0.55 ms with 7 shadows. One vertex block and a PRIM a capsule (`p4_capsule_batch`, b547): within noise, kept. Same masks (frozen-animation screenshots). Measured and removed: premultiplied model x shear, s16 3D-mode vertices, prepared fans by GE morphing (no gain). [docs/draw_state.md](docs/draw_state.md#b547-b552-capsule-shadow-pass-made-cheaper-psp-measurements)
- `p4_capsule_stats` prints its counts on a second line (the first was cut off), with rigid bounds rebuilt and the fan fill time.

## b539-b542 (2026-11-28)

- `p4_matfx_env_ge` on by default (b542): env-mapped skinned characters stay GE-skinned with the env pass on the GE instead of being skinned on the CPU. PSP, a Heaven battle with three angel Shadows: 94-99 -> 66 ms a frame (CPU skinning 12 calls / 5.5 ms -> 0); picture judged the same. Skin cache files are rebuilt once (skin.h changed).
- Field collision: the b467/b472 grid subset is off by default (`p4_col_grid 0`, b541). On Heaven's 9th floor it missed floor and wall triangles RW found (the party rose into the air and walked out of the map); the atomic box skip stays (check mode: 0 diffs). b540: morphing geometry goes to RW whole. b539: check mode logs subset mismatches.

## b538 (2026-11-27)

- Prepared world packets v3 for guarded static geometry (P4ST_WORLD: flat 16-bit vertices, original order in runs of N triangles, inside runs as merged PRIM ranges, crossing runs cut in place) and `WD_PACK` in the field passes (no RenderWare body; `p4_world_pack`). `tools/psp_static_pack.py --world-path PATH --run N`. Test packs with only `F222_001.P01` in world form; the default pack is unchanged. PSP, encounter 512: 73.2 -> 48.6 ms a frame with runs of 8 (16: 53.8, 32: 59.8). [docs/guard_offline.md](docs/guard_offline.md#b538-prepared-world-packets-for-encounter-512-psp-results)

## b536-b537 (2026-11-27)

- `p4_camlog N` (diagnostic, port/camlog.h): N frames of the camera and the static atomics seen into camlog.bin; `tools/guard_offline.py` replays it against the ISO's geometry and compares batching schemes for CPU clipping. Battle 512 (Shadow Yosuke): ~35.6 ms a frame is RenderWare's body for ~70-80 guarded atomics (~220 us fixed each); only ~6 triangles a frame need cutting; the reVC-style grid cuts tested triangles 575 -> 414. [docs/guard_offline.md](docs/guard_offline.md), [docs/revc_reference.md](docs/revc_reference.md).
- Disk thread priority 0x28 -> 0x1a (b537): in a CPU-bound battle the b535 thread never ran (two jobs waited for minutes).

## b535 (2026-11-27)

- Crash fix: pressing R in a battle (b534 on a PSP: exception 5 in `btlUiSetOrigin` from `btlSelectionDrawTargetFrame`, badvaddr 0x4229dd83). `btlUnitGetAttachedSphereCenter` writes three floats into a two-float stack array; the third overwrote the saved UI work pointer. Census fix: the array holds four floats (tools/psp_census.py FIXES).
- Disk thread (`port/disk_jobs.h`, `p4_disk_jobs`): static pack group reads and skin cache writes run on a low-priority thread instead of the drawing thread. b534 on a PSP: one 8 KB group read took 861 ms in a cutscene, 10 skin cache writes 1.09 s in a battle's first frame. b535: group reads 20-200 ms on the disk thread, none in the frame (the geometry draws the plain way until its group is in).
- Skin weight groups that keep vertex colours store them as 16-bit (5650, or 4444 with alpha) instead of 8888; the other groups already had none. Skin cache files version 2 (the old ones are rebuilt once).

## b533-b534 (2026-11-27)

- Static pack P4ST v3: local entries without index buffers and with 5650 colour (the static lists' b393/b411 form). On a PSP the v2 entries' index buffers cost Heaven ~10 ms of GE time a frame (50 ms frames); v3: GE 24.5 ms a frame as with the pack off, 33.6 ms frames, picture the same. `p4_static_pack` on by default again (b534, PSP boot: 33.8 ms frames, GE 24.3 ms). A v2 `p4static.bin` is refused (run Prepare P4 again); without a v3 pack the PSP makes v3 entries itself. [docs/static_pack_ge.md](docs/static_pack_ge.md)
- `tools/test_static_pack.py` builds its native checks with MSVC when there is no gcc.

## b532 (2026-11-27)

- `p4_static_pack` off by default again. Real PSP, Heaven (hitch log off): pack on 50 ms frames (GE 36.7 ms a frame), off 33.6 ms = 30 FPS (GE 24.4 ms); b481-b529 were at 30 FPS. Not vertex work (16x16 scissor: GE +0.3 ms) and not a change of geometry, material state, mip levels, culling or overdraw (GE dumps of the same view compared); the pack's draws keep index buffers and 8888 colours, which the static lists drop (b393 `p4_static_flat`, b411 `p4_static_colour16`). The implementation and b531's recorded pack lists stay. [docs/static_pack_ge.md](docs/static_pack_ge.md)
- `p4_exp_scissor` 2..99: a centred box of that percentage of the width and height (1 stays the 16x16 corner), for GE time against fill.
- `tools/ge_dump_compare.py`: two GE dumps side by side (draws, vertices, triangles, state per draw, texture formats and levels, coverage and depth estimate, by state group and by texture). `tools/psp_static_pack.py --flat`: no index buffers. `psp_probe_ab.py`: `p4_hitch_ms` as a control (the hitch log costs ~10 ms of CPU a frame over PSPLink; benchmarks run with 0).

## b531 (2026-11-27)

- Pack geometry drawn as recorded lists: since b530 every atomic drawn from `p4static.bin` took RenderWare's body and the per-mesh path every frame (the field's direct path never learned it; PPSSPP margaret route: ~52 bodies a frame at the end of Heaven). A whole pack draw is now recorded once (state + the packet's template CALLs, no matrices or addresses) and replayed as one CALL; the field passes keep it as a direct entry and defer its emission. PPSSPP: Heaven end 768/768 pack hits as one CALL, bodies 7686 -> 2048 per 256 frames; battle 1280/1280. A second draw of the same atomic in a state the pack refuses (battle, every frame) no longer drops the pack binding. Not yet run on a PSP. Plan and audit: [docs/render_pipeline.md](docs/render_pipeline.md).

## b530 (2026-11-27)

- `p4_clut_pack` on by default: the 32-bit texture copies come from `p4clut.bin` (built by the preparation utility from the player's ISO; it covers all 34 32-bit textures of the game) instead of a median cut at the first bind (Heaven cloud plane: 162 ms each field load, PPSSPP). No pack: built on the PSP as before. Margaret route (PPSSPP): `clut pack hit 256x256`, `clut32 made 0`, picture correct.
- The skin disk key hashes only whether a material's alpha is 255 (all the build reads), not the whole colour: a model being faded in got a new build and a new file in `skin/` at every field load. Stress run (PPSSPP, 9 warps): after the first pass every skin read from disk, none built.
- `p4_static_pack` on by default with `p4static.bin` v2: static geometry grouped by disc file and read in one go when the game opens that file (ADXF_Open), instead of one stick read per geometry at its first draw (PPSSPP stress run, field 63: a 6.6 s first frame). Groups live in the arena while drawn, go before a movie and, least recently drawn first, when the arena is short. Pack drawn geometry drops its recorded static list. No mesh simplification any more (`--error 0`). Stress run: arena peak 8121 -> 7113 KB, 164 -> 0 refusals, hitches 71 -> 61. p4static.bin is a required build artifact. Without it (only the EBOOT copied, or a b451 pack) the PSP makes the same entries itself on the first visit of each place, at most 3 ms of CPU a frame (`p4_static_build_us`), and saves them in `static/` at the next loading point for later visits (PPSSPP stress run without the pack: hitches 60, 7.8 s, as with it). [offline_caches.md](docs/offline_caches.md#static-geometry-pack-b530)

## b529 pre-release (2026-11-27)

The issue #24 crash fix, a stale-pointer audit and fewer runtime paths (b525-b528: no new optimisation). Checked in PPSSPP only (battle_b177 and margaret routes against b524, the field-reload stress run); not yet run on a PSP. Host validation: [docs/build_validation_b529.md](docs/build_validation_b529.md).

- b525: failed experiments removed with their code: `p4_ge_split*`, `p4_static_chunk`, `p4_static_gate`, `p4_guard_snap`, `p4_strip_prims`, `p4_state_call`, `p4_chain_strips`, `p4_compact_immediate`, `p4_eff_rotate`, the distance skin LOD `p4_skin_lod_*`/`p4_skin_far_*`.
- b526: correctness fixes always on: `p4_hanim_nan_fix`, `p4_hanim_key_span`, `p4_look_fix`, `p4_skin_finite`, `p4_skin_free_wait`, `p4_2d_nan_drop`.
- b527: proven paths without their off switch: `p4_ge_raw`, `p4_ge_compile`, `p4_skin_strip`, `p4_strip_pack`, `p4_world_direct`, `p4_col_cull`, `p4_frame_lazy`, `p4_skin_guard_box`, `p4_swizzle_textures`, `p4_mipmaps`; the unreachable s16 static-list position packing removed.
- b528: `p4_ge_static_clip`, `p4_sl_trust`, `p4_mesh_strip_pack`, `p4_video_keep` removed.
- b529 (issue #24): a destroyed bone hierarchy is dropped from the lazy-frame table; a new model at a freed root address matched the dead entry and read freed memory (bus error in `flz_find` after a dungeon floor reload, PSP-3000).
- b529 audit of port tables that keep game pointers: a destroyed hierarchy's anim state and a destroyed interpolator no longer match a new object at the same address; a world-direct entry is used only while its bucket node still holds the same atomic, frame and geometry (`stale` in the world direct log line). Mesh, skin, static-list, key-map, render-target and cloud caches were checked: they compare pointers or own their copies.
- b529 profiling build: `p4_poison_check 1` fills every freed heap block with `0xFFEEFEEF`; `tools/psp_stress.py` turns it on and warps between three fields in PPSSPP. With the #24 fix taken out it faulted in `p4_hanim_update` at the first warp; with it, 9 warps clean.
- [docs/runtime_controls.md](docs/runtime_controls.md) is generated from the source by `tools/p4_controls.py`; the b366 list and older validation records moved to [docs/archive](docs/archive/README.md). [AGENTS.md](AGENTS.md) holds the working rules.

## b495 pre-release (2026-11-25)

Fixes on top of b494. Not yet run on a PSP in this release session.

- When the game archives are missing (an "EBOOT only" preparation), the EBOOT now says which files are missing and how to prepare them, then exits, instead of failing later (issue #20).
- From the persona4-portable fork: the disc archive parts are opened on first read, a truncated or malformed `p4files.idx` is refused, and a frame with nothing drawn no longer shows a stale buffer, and a log line cut at the buffer size still ends with a newline.
- The EBOOT has its own XMB icon and background (ICON0, PIC1).
- Utility: the preparation uses up to 16 workers (the CPU count) instead of 4.

- Crash catcher (issue #21: hard power-offs with nothing in the log). On a CFW with KUBridge (ARK, PRO, ME) the EBOOT writes a small kernel module, `p4crash.prx`, next to itself and loads it; it registers the default exception handler. A crash in the game then writes `p4crash.txt` in the game folder (thread, exception, EPC and `ra` as `p4+offset`, BadVAddr, all registers, the code addresses on the stack, and the last 16 KB of the log including the lines the writer had not saved yet) and returns to the XMB instead of hanging and powering off. The log says `crash catcher: ... handler 00000000 (on)` when it is active. An empty `CRASHTEST` file next to the EBOOT crashes on purpose at boot to check it. PPSSPP: the module loads, the handler is not available there (`(off)`), the game runs as before. Not yet run on a PSP.
- Dialogue portraits no longer hitch when they appear (issue #22). Since b491 every big 8-bit 2D image is resampled once to the PSP's size, and that ran all at once at the first draw: ~0.13-0.3 s of CPU per portrait (PPSSPP clock). It now runs ~2 ms a frame (`p4_swz_step_us`), the original image drawn until the copy is done (~50 frames); one-index windows are copied without filtering (68% of a portrait), and the nearest-colour search looks only at the 4x4 source texels around each output texel instead of all 256 palette entries. PPSSPP, Margaret route: portrait picture unchanged, 126 ms over ~53 frames instead of one stall. Not yet run on a PSP.

## b494 pre-release (2026-11-24)

Fixes on top of b493. Not yet run on a PSP in this release session.

- FPU traps are now off on every game thread, not only the PSP main thread (FCR31 is per thread). With traps on, a NaN compare on a game thread powered the PSP off with no error: the likely cause of issue #19 (hard crash during Chie's dialogue at the Junes food court, PSP-3000). PPSSPP does not emulate FPU traps, so this needs a PSP to confirm.

- Texels and palettes of destroyed rasters, and dropped 2D/CLUT8 copies, are freed only after the GE finishes the list that may still read them. With double-buffered lists, freeing at once let the memory be reused under the GE (possible one-frame texture garbage). Found by the persona4-portable fork's QA (raster/CLUT lifetime). PPSSPP: title, load screen and a field load run clean; battle and PSP not checked yet.
- Utility: the VAG audio encoder now lives in `helpers/p4meshopt.dll`; the separate `audio_vag_encoder.exe` (flagged by some antivirus software) is gone. Its output is byte-identical, so converted audio caches stay valid.

## b493 pre-release (2026-11-23)

Port and utility changes since b450. "PSP" figures come from profiling builds at 333 MHz on the named scene; the b493 XMB executable produced by the utility has not itself been run on a PSP in this release session.

### Changes retained (on by default unless noted)

| Builds | Change | Evidence / result |
|---|---|---|
| b451 | Offline static geometry pack (`p4static.bin`): integer s8/s16 vertices, meshoptimizer simplification and strips, conservative bounds, relocatable GE templates | The utility generates and installs the pack (about 54 MB on the memory card). Runtime consumer **off** (`p4_static_pack=0`) pending PSP validation. Details: [offline static geometry](docs/offline_static_b451.md). |
| b453-b461 | Field passes draw prepared-list atomics from flat arrays instead of walking RenderWare (`p4_world_direct`) | PSP: Heaven 41.0 -> 37.9 ms CPU, Junes West Entrance 52.8 -> 44.4 ms; RW callbacks 210 -> 47 a frame; pictures unchanged, check mode 0 list diffs. |
| b462-b463 | Gated lists in the direct path (`p4_static_gate`, **off**); mid-game route replay for testing | Clouds gain little: their chunks all cross the guard band. |
| b464-b472 | Field collision skips atomics a query cannot reach and limits big geometries to the triangles a world grid allows (`p4_col_cull`) | Heaven bridge run: collision 4.0 -> 0.7 M cycles a frame, CPU 62 -> 53 ms; check mode 0 diffs. |
| b473 | Bone frames written only when read (`p4_frame_lazy`) | Heaven standing: -0.6 ms CPU; dialogue -1.5..1.7 ms; no lost frames. |
| b481 | Direct field entries queued and emitted together in retail order (`p4_world_defer`) | Heaven: instruction misses 38.2k -> 36.6k a frame, about -0.4 ms CPU; picture unchanged. |
| b482-b493 | Title screen and 2D: swizzled copies of indexed 2D textures the game writes itself (`p4_swz_copy`); layers of 256x256 and larger prescaled to the PSP size with Lanczos-2, smaller images kept at level 0 | Title (PRESS ANY BUTTON): 10 FPS -> ~30 FPS (GE wait 55-60 -> ~6 ms, b490 measurement). Battle HP gauges and text kept sharp. |
| b485 | Movie and audio restart run in watched threads; 4 s without progress skips the movie instead of freezing | Mitigates Media Engine RPC hangs ([notes](docs/audio_video_hang.md)); title attract loop of 7 movies without a stall. Not proof that every hang is gone. |

### Fixes

- b486, b489: battle HP gauges read empty: textures the game locks keep their original, and small 2D copies have no mip levels.
- b488: freeze after a battle or a field change (bus error in the world-direct report reading freed geometries).
- b491-b492: blurred menu and save-screen text from prescaling small 8-bit images.

### Experiments left off

- b480 native effect rotation helpers (`p4_eff_rotate`): exact over ~38k calls, no gain.
- b474-b479 profiling found Heaven's orbit particle emitter costs ~0.65 M cycles a frame; not yet optimised.

### Validation and limitations

See [b493 validation](docs/build_validation_b493.md). Title-screen and battle-gauge pictures with the final b493 copies, movie hangs, heap fragmentation after scene changes and slower heavy scenes still need PSP checks. No complete playthrough or stable whole-game 30 FPS is claimed.

## b450 pre-release (2026-11-21)

Source-build utility and port changes since b388. Hardware results below come from the named diagnostic builds at 333 MHz; the b450 XMB executable needs its own gameplay validation. A smaller buffer or faster CPU section does not imply an FPS gain.

### Changes retained

| Builds | Change | Evidence / result |
|---|---|---|
| b389 | Whole-block texture swizzling, one flush per mip chain, allocation rollback | Adapted from MeMeNT0xMoRii/persona4-portable; avoids partial raster allocation on failure. |
| b390-b411 | Weight-group skin batches, flat vertex streams, compact vertex colours; static lists in render targets | Current rendering paths; scene coverage and benefit vary. No release-wide FPS claim. |
| b405 | PSP Go launch/storage handling; Rush/Stop bar placement | Fork adaptations retain attribution in source. |
| b424-b427 | MPEG firmware library allocated below 0x0A000000; source release linker fixed | Address-placement mitigation; movie hangs recurred in b433, so this is not a confirmed general fix. |
| b436-b445 | GE-native static lists: compact s16/s8 positions, strips, bounding boxes and uniform-colour handling | Heaven PSP: list data 2.65 -> 1.62 MB, picture unchanged; CPU unchanged. Enabled. |
| b439 | Static list keys use only the generations of rasters actually bound | Stops unrelated font texture updates from rebuilding room lists; prior dialogue rebuild spikes reached 445 ms. |
| b446 | Atomic rendering hot code grouped together | PSP: atomic instruction misses 17.6k -> 15.6k, about 0.4 ms saved in that section; total frame misses unchanged. |
| b448-b449 | 2D state cache enabled, texture-only path and miss diagnostics | Heaven result within noise; dialogue coverage still needs measurement. |
| b450 | Optional direct sprite/glyph state and GE strip path | Default off (`p4_ui_native=0`); requires PSP image/time A/B. |

### Short PSP FPS results

Recorded hardware comparison from the b390-b400 optimization session (333 MHz, profiler off); this is historical evidence, not a fresh b388-to-b450 A/B.

| Scene | Before | After (b400) |
|---|---:|---:|
| Entrance | ~15 FPS | ~23 FPS |
| Junes West Entrance | ~15 FPS | ~23 FPS |
| Heaven, 10th Paradise | ~15 FPS | Not confirmed |

The earlier Paradise 30 FPS report was withdrawn after the test scene was identified as Junes.

### Experiments that did not justify enabling

- Guard disabled: about 42 versus 51 ms CPU while running in Heaven, but cloud smearing and battle floor holes. Kept enabled.
- Long-edge subdivision: clouds improved in one route, but battle geometry grew from 8.4k to 164k triangles, reached 7.5 FPS and exhausted the list/heap budget. Experimental splitting remains off.
- Static chunks, gate lists and guard snapping: no useful measured gain on the tested route; off.
- Constant-pose animation shortcut: no gain in field 63, slower; removed.
- Offline static strips and CLUT packs: very little coverage in Heaven (22 static hits, one texture), no measured frame gain. Their consumers remain off.

### Preparation utility

- Accept the original USA ELF and the tested USA UNDUB ELF by full SHA-1. Unknown executable modifications remain rejected. The selected disc supplies its own voice/movie/container data; installations from different ISOs must use separate output folders.
- Generate both skin and static mesh strips (`p4strips.bin`) and offline texture palettes/indices (`p4clut.bin`) from that ISO. Include the converter sources, frozen Pillow runtime and license, verify both pack hashes, and install them alongside EBOOT in both build-only and full preparation.
- Compact static GE command lists still compile at runtime. The standalone LOD producer has no runtime consumer in b450 and is not part of automatic preparation.
- Source snapshot and utility omit external checkouts, other-game decompilation sources/research notes, game assets and generated executables. Retain fork credits in README, notices and source.

### Validation and limitations

See [b450 validation](docs/archive/build_validation_b450.md) for the actual frozen-package checks. Selected older hardware measurements are in [the b366 audit](docs/hardware_b366.md). Movie hangs, heap fragmentation after scene changes, fusion glow flicker and slower heavy scenes remain open. No complete playthrough or stable whole-game 30 FPS is claimed.

## Earlier b354-b388 release

Builds b354-b388 (branch `perf/offline-mesh`, merged into `main` on 2026-11-18), published as the b388 pre-release.
Each entry lists what was tried and what it gave. "PSP" means a real PSP at 333 MHz
with the profiler off. "PPSSPP" figures are emulated cycles: they show where the work is,
not how long it takes on a device. The test scene is the Margaret dialogue
(b360-b366 PSP: CPU about 48 ms, about 67 ms a frame, 14.8 FPS) unless another scene is named.

## Kept on

| Build | What was tried | Result |
|---|---|---|
| b365-b366 | GE words (state, texture binds, matrices, light, blend, stencil, fog, draws) written directly instead of through libpspgu (`p4_ge_raw`) | PSP: off costs about 4 ms CPU and 75.7-77.7 ms a frame. **On.** |
| b383 | RenderWare cull mode for lit untextured meshes without prelight (`p4_cull_back 3`) | The limousine's blue floor patch is gone on the PSP. Culling every 3D mesh (1/2) cut holes in curtains and walls. **3 on.** |
| b385 | Skin guard: a bone whose sphere leaves the guard band is tested again with the box around its vertices (`p4_skin_guard_box`) | Velvet Room, Satan after a fusion, PSP: 41.6 ms CPU / 24.0 FPS -> 30.8 ms / 29.7 FPS, 0 fallbacks. **On.** |
| b386 | Back-face culling for every Im3D draw with cull mode 2 (`p4_im3d_cull`) | Fusion cards show their faces on the PSP. **On.** |
| b377, b388 | CLUT8 copies of 32-bit textures (`p4_clut32`) | Cloud plane as CLUT8: GE after the CPU 26.1 -> 21.1 ms, same picture (b371). b388 extends it to every 32-bit texture (min size 0) with a hashed slot table (256 slots, 8 probes). The copy costs about 0.34 s per 256x256 at first bind: to move offline. **On.** |
| b388 | Guard cut skipped for geometry whose triangles are short relative to their depth (`p4_guard_big 1.0`) | PSP b366: 256 uncut, 0 cut, no frame change in the dialogue. Default on since b388; check near the camera in other scenes. |
| b388 | Characters skip the bone-sphere guard test (`p4_skin_guard 0`) | PPSSPP: sguard 241k -> 185k cycles a frame. Default 0 since b388; may leave small holes when the camera is inside a character. |
| b366 audit | Triangle strips for skin batches and strips packed on the PC (`p4_skin_strip`, `p4_strip_pack`) | PSP: strips off 83.4 ms a frame (12.0 FPS), pack off 78.4 ms (12.75 FPS), against about 67.6 ms. **Both stay on.** |
| b366 audit | Model preparation skipped in skipped ticks (`p4_skip_model_lite`), bone skipping in skipped ticks (`p4_frameskip_bones`) | Off costs about 3.7 ms and about 4 ms CPU. All animation shortcuts off together: 61.6 ms CPU / 78.1 ms a frame. **On.** |

## Measured and left off

| Build | What was tried | Result |
|---|---|---|
| b364 | Double-buffered command lists: the GE runs list N whole while the CPU writes N+1 (`p4_list_double`) | PSP: 47.9 ms CPU / 67.3 ms a frame, inside the baseline range. **Off.** |
| b358 | RenderWare frame sync keeps the bone LTMs the pose just wrote (`p4_sync_skip_fresh`) | PPSSPP check: 0 differences, about 430-670 multiplies a frame saved. PSP: -0.6 ms CPU, no frame gain. **Off.** |
| b360-b361 | Bone frames written only when read (`p4_frame_lazy`) | PPSSPP: kmat 217k -> 148k cycles, same picture. PSP: -1.5 to -1.7 ms CPU, no frame gain. **Off.** |
| b359 | MatFX env pass on the GE for GE-skinned characters (`p4_matfx_env_ge`) | Not exercised: the tested scenes have no skinned env-mapped atomics. **Off.** |
| b377-b378 | The port's caches in their own 12 MB arena (`p4_arena_kb`) | PSP, field 20: the arena filled up (largest free block 4 KB, about 7400 refused allocations a window), static lists re-recorded every frame, 106 ms a frame. **Off** until every cache has a budget that fits. |
| b379-b384 | A frame the game does not clear starts from the frame shown before it (`p4_keep_previous`) | Fixed the fusion-glow flicker on the PSP, but the GE cost in Heaven and field 20 (90-109 of 128 frames) was not measured. **Off again** (b384); the flicker is open. |
| b366 audit | Lazy interpolation, far animation, held AddAnimTime, native AddAnimTime alone | About 1 ms CPU or less each, no clear frame gain. Lazy and far stay on as before. |

## Diagnostics added

| Build | Tool | What it showed |
|---|---|---|
| b354-b355 | Timing of static-list recording; draws without a list counted by cause; histogram of guard-cut triangles | The ceiling of an offline (PC-built) static pack, and why lists are refused. |
| b356 | Profiler sections on the system clock without the thread profiler (`p4_prof_clock`) | Where the work is in PPSSPP. |
| b358 | Bone frame census (`p4_frame_census`) | About 640 bone frames written a tick, about 35 read. |
| b362 | Probe bits 128/256: hide only characters or only scenery | PSP GE alone about 26 ms: 8 characters 10.6 ms, 2D 8.4 ms, translucent cloud and floor planes and 84 flowers make most of the rest. |
| b363 | Per-frame CPU/GE timeline (`p4_timeline`) | CPU 47.8 ms and GE alone 26 ms, yet 67 ms a frame: they do not overlap. See [docs/ge_frame.md](docs/ge_frame.md). |
| b377 | Heap map (`p4_heapmap`), 2D texture census | The bus error after battles: a 2 MB request with 18 MB free in pieces, largest 1.4 MB. |
| b387 | Guard cut census per geometry (`p4_guard_census`), camera near/far in the log | Battle 512 cuts 1400-7300 triangles a window from two geometries (long edges about 6700 and 1100); Junes 0. Input for offline tessellation. |
| b388 | `p4_guard_tiny`: skip the cut for tiny geometry at any depth | Off; pick the length from the b387 histogram. |

## Preparation utility

- Build-cache paths stay under 250 characters: the job folder is named by 16 hex characters instead of 64,
  and the build stops early with a clear message when the longest workspace path plus 24 characters for
  compiler include joins would pass 250 (a deep custom cache folder). The freeze step reports its longest
  temporary path through the same check.
- The utility builds the character strip pack (`p4strips.bin`) from the player's ISO and installs it next to the
  EBOOT. Earlier packages never made it, so their EBOOT built strips on the PSP: 78.4 ms a frame against 67.6 ms
  with the pack (b366 audit). The frozen executable's process pool hung until `freeze_support` was called and the
  task function was passed by module name.
- `pack-pbp` takes ICON0/PIC1 from a local, git-ignored `build/icons/` when present. No artwork is
  shipped; packaged builds without icons stay byte-identical to the reference.

## Documentation

- [docs/hardware_b366.md](docs/hardware_b366.md): the b366 PSP audit (34 arms, 13,056 frames).
- [docs/cpu_live_b366.md](docs/cpu_live_b366.md): live CPU capture.
- [docs/animation_psp.md](docs/animation_psp.md): P4 animation costs and pose-path measurements.
- [docs/archive/runtime_controls_b366.md](docs/archive/runtime_controls_b366.md): all 230 runtime switches (translated to English).
- [docs/ge_frame.md](docs/ge_frame.md), [docs/visual_issues.md](docs/visual_issues.md): GE frame and fixed visual issues.
