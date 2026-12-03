# Memory audit (b584-b586, PSP, 2026-12-01)

Real PSP (64 MB model) over PSPLink, unprofiled. Census build: an empty `MEMSTAT` file in the game folder turns on
the allocation census from boot (b584); pokes `p4_memstat_rows 250`, `p4_mem_audit 1`, `p4_arena_sites 1`.
Game allocations are booked by retail's own allocation tags (`chkmemAllocSiteTag(file, line)`, a census FIX keeps
them), untagged `chkmem*` calls (RenderWare's `RwMalloc`) by their caller (b585), the port's by return address.
Rows named with `psp-addr2line` and `build/census/markers_cache.json`. Snapshots: Heaven after boot, Junes West
Entrance, tank battle 578 (from Junes), Junes again after the battle.

## Where the 52 MB go

| region | KB | what |
|---|---:|---|
| `.text` + `.rodata` | 3,980 | code |
| `.p4image` | 4,140 | the game's data image (fixed address) |
| `.bss` | 3,519 | of it `vertex_store` 3,000 (frame vertex pool, 2 x 64 K vertices) |
| heap used | 29,315-30,362 | below |
| heap free / not yet claimed | 1,495-3,001 / 8,684-10,116 | headroom: ~11.6-12.0 MB in every scene |
| kernel free | 2,072 | |
| volatile block (0x08400000) | 4,096 | idle outside movies (the MPEG player's) |

Heap used, by owner (Junes; Heaven / battle where they differ):

| owner | KB | notes |
|---|---:|---|
| arena (port caches) | 8,192 reserved | **used 4,266-4,874, peak 4,958**: 3.2-3.9 MB reserved, never touched in these scenes |
| RenderWare resource arena (`ResourcesInit`, `RwResourcesSetArenaSize(0x380000)`) | 3,584 | **used 0 bytes** (`RwResourcesGetArenaUsage`, b586, title): a PS2 instancing cache the PSP renderer never fills |
| heap reserve (b520) | 2,560 | held empty on purpose for big file loads |
| port frame pools (`func_003fe700`) | 2,976 | screen feedback copy 1,024, display lists 1,024 (peak use 16 K of 128 K words in the field, 121 K in the worst scene), indices 384, guard clip 512 + 32 |
| audio | 2,582-2,678 | banks HD/BD/SQ (`load_file`) 1,671, `p4_audio_init` 609, `mdlSE.c:73` 302-398 |
| animation keys (`RtAnimAnimation`, read by `func_003d53c0`) | 1,391 (Heaven 1,849, battle 1,818) | first listed here as `_rwSList` arrays: wrong, see b587 below |
| RenderWare geometry (create, lock, mesh) | 840 (Heaven 1,222, battle 726) | the original vertex/UV/prelight/index arrays |
| RenderWare free lists | 480 | |
| other RenderWare callers | 513-758 | |
| textures: swizzled 3D (heap) | 1,583 (Heaven 1,662, battle 476) | replace the rows: no second copy |
| textures: raster rows + palettes (heap) | 1,324 (battle 1,483) | never swizzled; at the title 375 rasters, 2,184 KB rows, 10 of them >= 64 KB hold 1,408 |
| file buffers `sdkCdvd.c:250` | 735-1,133 (peak 4,876) | |
| tagged game data (rest) | 1,385-1,521 | largest: `main.c:707` 392, `k_fldData.c:148` 141, `frFontRaster.c:39` 135, `cldScheduler.c:63` 128, `k_fldUnit.c:536` 98 |
| memstat table | 768 | census builds only |

Port caches (inside the arena), KB:

| cache | Heaven | Junes | battle | Junes again |
|---|---:|---:|---:|---:|
| static lists (made at run time) | 566 | 1,189 | 51 | 1,187 |
| static pack groups (offline `p4static.bin`) | 531 | 924 | 1,139 | 1,139 |
| skin GE entries (memory-stick cache) | 358 | 277 | 336 | 277 |
| animation tracks | 99 | 85 | 228 | 70 |
| mesh cache | 70 | 18 | 191 | 24 |
| far stand-ins | 194 | 0 | 0 | 7 |

## Duplicates

- **Static geometry is held up to three times**: RenderWare's arrays (840 KB at Junes, still read by collision and
  by the fallback path), the offline pack group (924 KB), and the static lists recorded from it at run time
  (1,189 KB). The lists are CALL templates plus state around the pack's vertices; for a world packet they repeat
  what the pack already is.
- **Textures**: 3D textures are swizzled in place (rows freed), so no copy. 2D/UI rasters stay in rows (1.3-2.2 MB)
  and are read by the GE as rows; CLUT8 copies (`clut32`) are small (20-124 KB).
- **Skinned characters**: RenderWare geometry + skin GE entry (277-358 KB) + skin-list buffers (3 copies of the
  bone words). The skin entries come from the memory stick, built once per PSP.
- **Animation**: tracks 70-228 KB on top of RtAnim's keys (budget 1 MB); small.

## After scene changes

Junes -> battle -> Junes: game +51 KB, port +70 KB, arena +231 KB (the battle's pack groups, 924 -> 1,139 KB, stay
until their room is needed: by design), heap free+unclaimed 11.7 -> 11.6 MB. Nothing material is retained.

## Plan, by megabytes for the work

1. **RenderWare resource arena, 3.5 MB**: measured unused. Shrink `RwResourcesSetArenaSize` (census FIX, switch to
   keep the old size); confirm the usage line stays 0 in a field and a battle first. No runtime cost.
2. **Fixed port pools, ~2 MB**: the screen feedback copy (1 MB, only feedback effects read it) and the display
   lists (1 MB) can move into the volatile block, which is idle outside movies (b499 tried the lists there and was
   switched off over a PSPLink-reset bus error and a missing curtain: retest before relying on it).
3. **2D textures as offline swizzled data, 1.3-2.2 MB of rows plus their CPU/GE cost**: as `tex_offline.py` did for
   ICO; the ten rasters over 64 KB hold 1.4 MB.
4. **Drop the run-time static list where the offline pack already has a world packet**: up to 1.2 MB of arena in
   town fields, and fewer re-records after loads; the pack's own prepared PRIM ranges are drawn directly.
5. **Arena size**: 8 MB reserved, peak 5 MB in these scenes (7 MB in the b569 pressure runs). Keep until 1-4 land,
   then size it from the worst scene.
6. Audio banks (2.6 MB resident) are the next large block; streaming them is a separate project.

**0x109**: no new cache. The per-atomic GE words already live in the skin lists (`SkinList`, built from the skin GE
entries); a replay should key off those entries and the clump's atomic list, not record a second copy.

## b587-b593: what was done with the plan (PSP, 2026-12-02, unprofiled unless said)

1. **RenderWare resource arena: 3,584 -> 16 KB (b587).** Both calls are wrapped at link time (`rwsky.c`
   `__wrap_func_003e22c0` size, `__wrap_func_003e1ff0` entry requests). Requests since boot, with the attract movie,
   Heaven, Junes, the tank battle and the field menu in one run: **0**. The first request ever would grow the arena to
   the game's size before it is served. `p4_rw_res_kb` is read once at the engine start (0: the game's size).
2. **The "_rwSList" rows are animation keys.** The caller `func_003d53c0` is the RtAnim stream reader: one block an
   animation, 0x18 + count x key size, tag 0x3001B (`mdlManager.c` reads them from the model files). The label was a
   wrong name match. Nothing was removed: the retail interpolator and the track builder read them. Shrinking them means
   another key format (compact keys made on the PC): not started.
3. **Run-time static lists, Junes 1,190 -> 301 KB (b588 census, b590).** World packets had no duplicate list at all.
   The duplicates were copies of one another: after a load every instance of a prop (10 + 10 carts of 54 KB) recorded
   its own list in the same frame, and from the next frame the instance memo drew them all from the first; 27 copies,
   857 KB, never read again. A recorded list now serves the next instances at once. Worst recording frame 276 -> 156 ms.
   What is left with own vertices are entries the pack refuses (alpha-tested textures) or does not hold.
4. **Screen feedback copy, 1,024 KB: on demand (b587).** It is read only with `p4_feedback_half` 0; the default keeps
   the copy in VRAM, so a default run never allocates it. A camera texture that takes the VRAM copy (`p4_rtt_scale` 1)
   allocates it first and falls back to the half-size slot when there is no room. That path was not run on the PSP.
5. **Vertex and index pools, and the 2.5 MB heap reserve: unchanged, on purpose.** 7,227 logged windows (b481-b586):
   normal scenes peak at 13-18 K of 64,000 vertices a half, but heavy battles and memory-pressure runs reach 63,957-
   64,000 (b524, b538-b553, b569, b583) and 94,422 of 98,304 indices. They are the fallback's memory.
6. **Offline PSP-native assets**: open. 2D rasters still in rows: 1.0-1.4 MB in fields and battles.

Heap used, Junes: 29.3 MB (b585) -> 24.7 MB (b587), the census table in both. Heap free + unclaimed, tank battle: 11.7 MB
(b585) -> 17.0 MB (b593, without the 0.75 MB census table): about 4.6 MB more room from these changes. Compare memory only
between boots of one kind: started right after a manual PSPLink restart the game gets a 4 MB smaller partition than after
`reset` (boot log `stack=babfcb8` against `bebfcb8`; the b587 tour was the small one, b585 and b593 the large one). Display lists stay out of the volatile block (b500's GE bus error is
not understood).

Census: `p4_mem_audit` 1 also prints `slaudit` (static lists by owner, idle and copied) and `memaudit pools since boot`.
### b594 notes (no PSP run)

- 2D textures: the b587/b588 censuses show 376-409 rasters in rows, 1,031-1,392 KB, of which only 4-8 are 64 KB or more
  (256-512 KB); the "ten rasters, 1.4 MB" above was the title screen. The large indexed ones already have an offline path:
  `p4_swz_copy` takes its swizzled, prescaled copy from `p4sprite.bin`. What is left is the original's rows staying in
  RAM next to the copy. Freeing them needs a way back for a lock or `tmxDmaCopy` write: not started, at most ~0.5 MB.
- The arena-growth wrapper: the `psp_link.py` and release link problem is in the CHANGELOG (b594). Its growth path and
  `p4_rtt_scale 1` are still not run on the PSP.
- b597 release on the PSP, to Heaven: the arena asked for 3,584 KB, got 16, entry requests 0. The growth path is still
  not exercised.
- b599-b600: the growth path above is exercised by `p4_rw_res_probe` (pokes; 2 a size no heap has, 1 a real growth). Found: the
  game's allocator writes to address 0 when it has no memory, so the old fallback crashed (b598 probe, exception 7); the
  wrapper now asks the heap first, logs "no room" and serves from the small arena. On the PSP: refused, grown to 3,584 KB, a second
  request without a growth; entry pattern read back without errors, usage back to 0. A grown arena stays until reboot.
- `p4_feedback_half` 0 with `p4_rtt_scale` 1: the 1 MB copy is made at the first camera texture (Junes: 4 textures at full size,
  the battle's too), no crash, picture right. Its "no room" branch was not forced.
