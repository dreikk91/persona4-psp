# VRAM layout and the upper 2 MB of eDRAM (b601-b604, 2026-12-02)

Real PSP at 333 MHz over PSPLink. Experimental and off by default: the game still runs in the standard 2 MB layout.

## Layout today (2 MB, `rwsky.c`, `im2d.h`)

| Region | Offset | KB | Used |
|---|---|---:|---|
| two 8888 frame buffers (stride 512) | 0x000000-0x110000 | 1,088 | always (the PS2 stencil is their alpha) |
| 16-bit depth | 0x110000-0x154000 | 272 | always |
| screen copy for feedback effects | 0x154000-0x1DE000 | 552 | only when an effect samples the screen; with `p4_rtt_scale` 1 camera textures take it and the copy moves to RAM |
| tail | 0x1DE000-0x200000 | 136 | camera textures (two 128x128x32 = 128 KB), capsule shadow mask |

Earlier VRAM experiments: the ICO port's CPU-copied VRAM texture cache was slower than RAM (replay 23 -> 15 ms with it
off); b394 kept a texture census to choose candidates and built no cache.

## The 4 MB mode works on this console

`tools/edram/edk.c` (kernel PRX, run from PSPLink without the game; functions by the CFW's finder, NIDs computed from the
names and checked against the SDK's libraries):

- `sceGeEdramGetHwSize` 4 MB, `sceGeEdramGetSize` 2 MB; `sceGeEdramSetSize(4 MB)` returns 0 and the size reads 4 MB.
- The upper 2 MB is memory of its own: a word in each half at the same offset keeps its value (6 offsets), and an address
  pattern over all 4 MB reads back with 0 wrong words.
- A PSPLink `reset` returns to 2 MB. Not tested: suspend/resume (needs the power switch), and whether the game must set the
  size again after a resume.
- The attract movie ran with 4 MB enabled (decode result 0, 0 late frames, stopped by a press after 20 frames); a whole movie
  was not played. Heaven, Junes and the battle load, unload and draw normally.
- PSPLink's `peekw` and `fillw` refuse addresses of the upper half.

`tools/edram/edu.c` (user PRX, 4 MB on): the GE draws the same picture from RAM, lower and upper eDRAM for vertices,
indices, a texture, a CALLed list and all four together (checksum of the screen equal); a moved vertex changes the checksum.

CPU cost of a D-cache miss line (2 MB walked over RAM while the GE draws 60,000 vertices, pixels scissored to 1x1):

| GE vertices from | CPU walk | a line |
|---|---:|---:|
| RAM | 61.4 ms | 468 ns |
| upper eDRAM | 22.6 ms | 172 ns |
| (GE idle) | 22.5 ms | 172 ns |

That is a saturating test: it bounds what removing GE reads can do for the CPU, and it is not the game.

## In the game: `p4_vram_pool` (b601, off)

`port/vram_pool.h`: the static pack groups' vertices copied once into 0x04200000-0x04400000, read back and compared (DMA
copy, 0 wrong words in every group of the tests), the groups' template addresses moved to the copy with the GE idle.
Only with the 4 MB mode on (`edk.prx` before the game); without it nothing changes. A poke flips it live. `p4_vram_pool`
2 zeroes the copies: with that the battle's curtains and columns vanish, so the GE does read them; the floor and carpet
stay, so they are drawn from other memory.

Tank battle, unprofiled, 3 interleaved rounds (frame ms): RAM 42.53 / 42.50 / 42.55, eDRAM 42.51 / 42.44 / 42.21.
**No gain outside noise.** Under the thread profiler, 3 rounds each:

| | CPU frame | memory stall | stall a miss |
|---|---:|---:|---:|
| static packs in RAM | 50.8-51.2 ms | 27.9-28.1 ms | 85.6-86.0 cycles |
| static packs in eDRAM | 50.8 ms | 27.7 ms | 84.5-84.6 cycles |

For comparison, `p4_exp_scissor` 1 (no texture reads or pixels) saves 0.45 ms, and eDRAM packs 0.35 ms more on top.

### Why: bytes a frame, not bytes allocated

`tools/ge_traffic.py` on a dump of this battle (`p4_ge_dump_now`, b604): 1,304 PRIMs; vertex and index bytes a frame:

| class | KB a frame |
|---|---:|
| CPU-built / other 3D, float | 258.9 |
| skinned (all weight counts) | 352 |
| 2D / screen space | 94 |
| static packs (all formats) | 104 |
| **all vertex and index bytes** | **809** |
| display list words | 72 (21 of them bone words) |

The pool held 1,139 KB, but the GE reads 104 KB of static packs a frame: about 13 % of the vertex bytes. Textures: 39 in
the census, `p4_tex_census` estimates 3.2 MB of reads a frame from sphere covers (an upper bound), 97 % of it in 188 KB;
every one in the list is CLUT8 or CLUT4 with mip levels. The dump has one 32-bit texture image (format 3), not identified.

The next candidates by bytes a frame, none tried: the float world meshes (214 KB, one vertex type), the skinned streams
(352 KB, immutable per model), and the ~190 KB of textures that hold 97 % of the estimated reads. From the scissor test
and the small stall-a-miss change, the ceiling for all of it in this scene looks like about 1 ms. The game's stall is
mostly its own misses: about 107,000 a frame at about 86 cycles, against 57 for an uncontended line (172 ns).

## b605-b627: spans, textures, skin streams, camera textures (`vram_span.h`, all off)

`vram_span.h` hands out the upper 2 MB as spans (first fit, 64-byte rounded); a freed span is not handed out again for 8
frames (the GE may still read it). Users, each with its own switch, all for immutable data copied once (DMA, then read back
and compared: 0 wrong words in every run):

- `p4_vram_tex` 1 (3: rank again): the hottest swizzled textures by `p4_tex_census`'s read estimate, up to `p4_vram_tex_kb`.
  b618: the way to the copy is a word in the texels' own head (`SwizzleHead.vram`), which every bind reads anyway. b605-b608
  walked every span at each of the ~320 binds a frame (+1.4 ms in Junes), b612 a hash. A texture that changes or is freed
  loses its copy at once (`raster_changed`).
- `p4_vram_skin` 1: the vertex and index arrays of GE-skinned characters, translated when a skin list is recorded; the arena
  free hook drops a copy with its block. b627: switching it off gives the room back.
- `p4_vram_lists` 1 (with `p4_vram_pool`): a static packet's own templates CALLed from the group's copy. b627: lists recorded
  with copies carry `vp_epoch` in their key, so a copy taken out of use is never CALLed again (the audit's dangling CALL).
- `p4_vram_rtt` 1 (b625, not run on the PSP): a camera texture that does not fit the 136 KB tail takes the last 256 KB of the
  upper eDRAM at full size instead of half size; 2: every new one does.
- b623 sleep: the power callback's resume sets `p4_edram_lost`; at the next frame every eDRAM switch goes off, the lists are
  made again for RAM, the copies are dropped, the size is asked for again. Not tested with the power switch.

PSP b626 (PGO build, 4 MB mode by `edk.prx`, animation frozen, 2 interleaved rounds, ms a frame):

| Arm | Heaven frame / CPU / GE wait | Junes frame / CPU / GE wait |
|---|---|---|
| base | 33.59 / 26.66 / 6.85 | 36.16 / 32.88 / 3.16 |
| textures (1,099 KB: 39 in Heaven, 17 in Junes) | +0.20 / -0.22 | -0.53 / -0.98 |
| skin streams (368 / 285 KB) | 0 / -1.53 | -0.72 / -1.58 |
| textures + skin | +0.26 / -1.72 | -0.05 / -1.54 |
| + static pack groups | +0.47 / -2.38 | -1.12 / -2.70 |
| + their templates | +1.14 / -2.32 | -0.60 / -2.11 |

The CPU gains are real (less bus contention for the CPU's own misses) but the frame does not follow: Heaven is held by vsync,
Junes is GE-bound, and the GE time itself does not fall (the GE wait grows by what the CPU saves). Kept off: up to ~1 ms in
Junes, a kernel PRX before the game, and sleep not tested.

**No duplicate in RAM (not done, by decision):** the RAM copy is what survives sleep. Skin originals are dropped after the GE
build (`p4_skin_drop_original`), so an eDRAM-only stream could not be rebuilt after a resume without the skin disk cache;
textures are the game's rasters (locks, alpha scans, far stand-ins read them); world packets keep their vertices for the CPU
clipper (uncached eDRAM reads are slow). The saving would be ~0.3-1.4 MB of RAM, which nothing is short of now.

## Open

- Suspend/resume in 4 MB mode; a whole movie in 4 MB mode; a field with camera textures.
- Enabling 4 MB from the EBOOT (the crash PRX's kernel path) rather than from PSPLink, and only behind a switch.
- Camera textures in the upper eDRAM (`p4_vram_rtt`) on the PSP; display lists in eDRAM.
