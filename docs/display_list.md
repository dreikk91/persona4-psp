# The frame display list (b721)

How the renderer bounds the GE command list of a frame, what its log lines say, and the issue #38 crash that this
design fixes. Code: `port/rwsky.c` (`LIST_WORDS`, `list_room`, `__wrap_sceGuGetMemory`, `list_spill`,
`list_give_back`).

## Layout and limits

Two frame lists of `LIST_WORDS` (128 K words, 512 KB) each, one heap block (`func_003fe700`). The CPU builds frame N+1
in one while the GE draws frame N from the other (`p4_pipeline`). Nothing in libpspgu bounds a list: every
`sceGu*` call writes words at `gu_list->current`. A list that runs past its end writes into the other list (which
the GE may be running) or into the heap block that follows.

| Limit (words from the list start) | Who stops there |
|---|---|
| `LIST_WORDS - LIST_RESERVE` (112 K) | 3D draws: atomics (clump, skin, MatFX), world sectors, world direct, static packs, Im3D, particles, clouds, env lists. `sceGuGetMemory` blocks stop taking list words here. |
| `LIST_WORDS - LIST_TAIL - 256` (124 K) | 2D draws (`im2d.h` `draw_body`, the UI quad path). So the HUD and the battle menus, drawn after the scene, keep 12 K words that 3D cannot take. |
| `LIST_WORDS - LIST_TAIL` | No check hands out the last `LIST_TAIL` (4 K) words. They hold what is written between two checks without a check of its own: one draw's state words, the late translucent pass (at most 32 meshes), `wd_flush`, and the frame's last words (FPS overlay, `p4_ge_prof` signal, `sceGuFinish`). |

Each check is `list_room(kind)` at the start of a draw, before any word is written: a refused draw leaves nothing
half-written. A refused 3D draw is left out of that frame only.

`sceGuGetMemory` (vertex and index blocks, the static world's cut lists, the late pass's copies) is wrapped. A block
that would pass the 3D limit is taken from the top of the frame's vertex pool instead (`list_spill`, the same region
`p4_flat_all` uses), written through the uncached alias so the callers need no writeback. Its first and last cache
lines are its own (the pool top also holds cached scratch, `skin_tmp`). There is no spill while a static or skin list
is recording, since a recording keeps its words past the frame. Only if the pool is full as well does a block go on
into the tail; the log counts these as `lost`.

`static_world.h` asks for the worst case of a packet's cut list (8 words a triangle), and normally uses a fraction of
it. `list_give_back` returns the unused end while the block is still the last thing in the list and the GE has not
been let past its JUMP.

`p4_exp_list_cap` (profiling builds only) applies every limit as if the list held that many words: use it to run the
limits in PPSSPP.

## Log lines

Every 256 frames:

```
display list peak 49445 of 131072 words; draws refused for room 0 (3d 0 world 0 2d 0 im3d 0 fx 0 env 0)
display list blocks 39881 largest 3456 words; from the vertex pool 0 (0 words), lost 0; given back 0 words; overruns 0
display list peak frame: words 3d 14999 world 1309 2d 13177 im3d 0 fx 0 env 0 shadow 20410 late 0 other 205; in blocks 29000
display list peak frame top:  shadow 968e560:3654 3d ab6a8b0:3214 ...
```

The third line splits the peak frame by kind. Words are booked at each check (`list_room_id`) and at each writer
that has no check of its own (`list_mark`: batched capsule shadows, the late translucent pass, camera clears), to the
operation that started there. "in blocks" is the share that came from `sceGuGetMemory`. The fourth line lists the
frame's 8 largest operations (kind, key, words). A frame past the 3D limit logs `TRACE display list nearly full` with
the same split (the first 8 times); a frame past the end logs `TRACE display list OVERRUN`.

### The detailed report (b722, release builds too)

Once a frame passes 3/4 of the list (98304 words; with `p4_exp_list_cap`, 4 K words before the 3D limit if that comes
first), every operation of the rest of the frame is recorded (`port/list_hunt.h`, fixed buffers, nothing allocated).
At present the report goes to the log and to `ms0:/PSP/GAME/P4/p4list.txt` (appended). The log ring also puts it into
`p4crash.txt` if the game crashes soon after. There are at most 4 reports a boot; after the first, a report is written
only for a frame at least 4 K words bigger, or for the first one with a refusal. Lines, all starting `LISTHUNT`:

| Line | What |
|---|---|
| `report N` | frame, game tick, words used and where the detail started, frameskip (skip, run, skipped), sequence, field, room, battle encounter |
| `words` | the frame's words split: GE commands, data in the list (`sceGuGetMemory` blocks; of it, reserved and never written, and given back), blocks in the vertex pool, lost |
| `kinds` | the split by kind, as above |
| `memory` | heap free and its top block (mallinfo only, no probing allocation), the cache arena, the mesh cache and its emergencies |
| `pool` | vertex pool used and taken from the top, indices, camera, RTT target, OT node |
| `frame top 0..7` | the 8 largest operations from the frame's start, with their first texture name |
| `draw 0..15` | past the trigger, the operations summed by (key, camera): count, words (data, pool), mesh draws, vertices, triangles, meshes, materials, OT node type, paths, where it first started; `rtt`, `REFUSED` |
| `repeat 0..7` | the same key drawn more than once with one camera |
| `op 0..11` | the largest single operations: list before -> after |
| `refused 0..7` | a refused draw or block: key, list position, limit and what was left, asked words, reason (`3d limit`, `2d limit`, `block: vertex pool full`) |
| `paths` (2 lines) | prepared-list counters that moved past the trigger, and the record and table counts |

Paths, one letter for each counter that moved during an operation: R instance replay, S static list hit, s static list
recorded, K skin list hit, k skin list recorded, C GE call hit, c GE call recorded, P static pack, W world keep, E env
list, u skinned on the CPU, G skinned on the GE, m a miss, x a refusal, e the mesh cache freed entries. The keys are
addresses: an atomic for 3d, a sector or atomic for world, the raster for 2d, the matrix for im3d, the capsule array
for shadow.

## Issue #38 (b632): battle menu flashing, then a crash

Reporter's `P4CRASH.TXT` (Kanji's Sauna, random battle, arena `f241_001`, PSP release b632):

```
TRACE display list nearly full: 127113 of 131072 words, frame 1958
TRACE display list nearly full: 131173 of 131072 words, frame 1961
CRASH exception 7 at 088c59bc (p4+c19bc) ra 08a84bcc badvaddr 3d0289f7
```

- EPC resolved against the b632 release ELF built by the package validation run (`build/psp/p4.elf` in its
  `--build-cache` folder: same sources and toolchain as the player's): `p4r_003e99a0` (retail RenderWare, frame hierarchy walk) at
  `lw s2,156(s2)`, called again and again from `mdlSyncAtomicMatFx`, i.e. a walk over a model's frames. BadVAddr
  `3d0289f7` has the form of a GE word: 0x3D is VIEWD (a view matrix element). A frame's child or sibling pointer had
  been overwritten with display list contents.
- Frame 1961's list ended 101 words past its end, into the heap block after the two lists. That is the corruption.
- The flashing menu comes from the same overflow. With the list past `LIST_WORDS - 4096`, b632 refused every draw
  whose check came after that point. The 2D UI is drawn after the scene, so it was refused first, and its frames
  alternated between drawn and refused.
- How b632 could pass its own limit by 4,197 words: `list_room` checked "used < LIST_WORDS - 4096" before a draw and
  nothing more. World sectors (battle stages are BSP worlds) had no check at all. `wd_flush` emitted up to 256 queued
  entries, each checked before the earlier ones' words were written. `sceGuGetMemory` blocks were any size (Im3D copied
  `count` vertices, 6 words each, after one check; static world cut lists ask for 8 words a triangle). And the 2D
  drawn last had no room set aside.

What made that frame need 127 K words, about 2.5 times the 31-49 K of the same arena in PPSSPP (encounter 527,
`f241_001`, b720), is **not found**. Not reproduced in PPSSPP:

- Encounter 527 (arena `f241_001`): peaks 31-47 K words.
- Encounter 515 (`f241_002`, Shadow Kanji): 35-51 K words.
- The same with every prepared list off (`p4_static_list`, `p4_static_pack`, `p4_world_keep`, `p4_skin_list`,
  `p4_mesh_call`, `p4_skin_call` all 0), as an extreme of a starved cache: field 63 47 K -> 63 K, battle 56 K.
- With `p4_frameskip_force 1` (the PSP's frameskip): 25-47 K words.

The reporter's log shows memory pressure just before the battle: "mesh cache emergency 12: freed 559610 bytes, 0
left" and "emergency 13: freed 0 bytes". Their earlier floor jumps with L+R+START may have added to it.

**Issue #38 stays open until a device report names the consumer.** The b722 report (above) is what to ask for: the
reporter plays b722 or later in Kanji's Sauna and sends `p4list.txt` (and `p4crash.txt` if it still crashes).

What b722 shows in PPSSPP (battle 515, profiling build): in every battle window the largest consumer is the **batched
capsule shadows** (`capsule_render`, kind `shadow`): 16-20 K words a frame, 40-73% of it, nearly all of it vertex
data in the list (the capsule masks, 18 vertices a capsule). b721 booked those words to the 3D draw before the flush.
The capsule volumes built for the reporter's battle (5 models, 46-78 pieces each, in their log) are about the same as
those of battle 515, so capsule shadows alone do not explain 127 K. Some atomic would have to draw several times, or
another kind would have to grow, and the device report says which.

## Validation (PPSSPP, b721 profiling build with PGO, against b720)

Route `tools/routes/f63.txt` loads the Heaven save. Then come a field request for field 63 room 1 and a battle
request, both poked into `p4_scene_req` through `P4_PRESS` (port/scene_menu.c; battles start only from a field).

- Same peaks as b720 everywhere (field 63 entry frame 83586 words in both, field 46-47 K, battles 31-51 K), no draw
  refused, no block from the pool, no overrun. Battle and field pictures unchanged.
- `p4_exp_list_cap 36000` in battle 515 (3D limit 19.6 K, 2D limit 31.6 K): 3D and world draws refused (up to 6,158
  per 256 frames), 2D refused 0, up to 37,576 blocks per 256 frames from the vertex pool, lost 0, overruns 0, no crash.
  The target menu, command bar and party panel all drawn, and only 3D models missing.
- Release build (`--release`) links: `.bss` margin 112 KB. The profiling build's is 34 KB.
- `list_give_back` did not run in these scenes: field 63, Heaven and the f241 battles never cut a static world packet.
- b722, same route: no report and no `p4list.txt` in normal play (no frame reaches 98304 words), peaks unchanged
  against b721 (battle RNG aside). With `p4_exp_list_cap 36000` poked after the battle starts: 2 reports, lines as in
  the table above. Encounter 515 identified, refusals listed with their limit, capsule batches split from the draws
  before them, texture names on the draws. 98 `LISTHUNT` lines in all. `.bss` margin: release 89 KB, profiling 9 KB.
- The OT node type (`ot`) needs the census FIX in `sdkOtFlushBuckets` to be compiled in: a local `build/obj` older
  than that FIX reads 0 (run `psp_census.py --compile`). Player builds compile everything.

## Still to do

- **PSP, not yet run** (the repository has no PSP lock; hand the build to the device session): Kanji's Sauna random
  battles reached by walking, repeated floor changes, several battles in a row, Persona summons and post-processing,
  and the tank battle 578 (static world cuts: `given back` must be non-zero, pictures unchanged). Compare CPU, GE
  (`p4_ge_prof 1`) and frame time against b632 and b720 on the same route. The extra cost per draw is one subtraction
  and three stores in `list_room`.
- `tools/pgo/rwsky.gcda` predates b721: the edited functions build without their counters (the profiling build grew
  14 KB of code). Retrain on the device before a release (docs/pgo.md).
- If a device log shows `lost` above 0, the vertex pool also ran out in that frame: the scene needs fewer words, not a
  bigger list.
