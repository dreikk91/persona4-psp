# Port caches: offline data with the resource's lifetime (plan, 2026-11-19)

Goal: during play (between loads) the port allocates nothing from the game's heap. What the PSP needs in its own
format is made on the PC and loaded with the resource it belongs to, and freed with it, as the PS2 game's own data
is. The few buffers that stay runtime-made are fixed pools taken once at boot.

## Why

b412 on the PSP, after Heaven (battle, events) going to floor step 109 (`f044_000` with the party models): a 2 MB
request failed with 19 MB free and the largest run 832 KB, the game stopped (log: `heap short: request 2048112`, heap
map after). The same failure as b373-b375. The cause is when the caches allocate, not how much: a cache block is made
after its model, at a moment of its own, between the game's blocks; it outlives or predeceases the model and leaves
holes. b376 put the caches in their own 12 MB arena; b378 turned it off (`p4_arena_kb 0`): the arena filled, the
static lists re-recorded every frame and a frame took 106 ms.

The PS2 had no such caches: VU1 converted the game's data while drawing. The GE cannot read those formats, so the
port converts on the PSP and keeps the result. Converting on the PC instead also removes the build hitches.

## What the caches held before the b412 failure

| Cache | Bytes | Offline | Notes |
|---|---|---|---|
| Skin GE batches (`skin_geometry`, skin.h) | 3.38 MB | yes | strips already from the PC (`p4strips.bin`, tools/psp_strips.py); keyed by geometry, LRU of 64 |
| Swizzled textures + mip levels (`swizzle_raster`, rwsky.c) | 6.70 + 2.12 MB | yes | replaces the original pixels; for a moment both exist, the original's hole stays |
| Static lists (static_list.h) | 2.24 MB | in part | vertex data offline; the command words depend on state at draw time |
| Mesh cache | 1.20 MB (budget 6 MB) | yes | the same vertex data as the static lists |
| Far stand-ins (far_lod.h) | 0.32 MB | yes | can be baked |
| GE call ring, particle spill, topology, guard results | 1 + 2 + 0.2 + 0.02 MB | no | runtime by nature: fixed pools at boot |

## How

- Side files keyed by a hash of the resource, as `p4strips.bin` is (the game's own RenderWare files stay as they
  are: the game parses them). Read per resource from the memory stick at load, not kept resident (`p4strips.bin`
  alone is 7.2 MB).
- Lifetime: allocate when the game loads the resource, free when it destroys it (hooks on the RenderWare
  create/destroy calls, by address as the other overrides). No LRU, no eviction during play.
- Every offline product has a `_check` mode that builds the PSP's own result and compares, as the existing switches
  do. A resource with no offline entry takes today's runtime path, so missing data costs time, not correctness.
- The offline converter must match the runtime conversion bit for bit for the switches that are on (skin pack,
  wsplit 2, nocolour, flat, palette 8; static flat, UV/position pack, colour16).

## Order

1. Skin GE batches: largest gain for the least new work (the batch cut and the strips are already on the PC).
   Variants by `lit`/`nrm` and `nbones` need settling first (what decides them at load time).
2. Textures: pre-swizzled pixels and mip levels, loaded in place of the originals.
3. Static meshes: vertex data for the static lists and the mesh cache; the lists keep recording their commands.
4. Fixed pools at boot for what stays runtime; then the arena (b376) again for any remainder, smaller and with
   per-cache budgets, and a refused block retried only after N frames (the b376 failure was the retry every frame).

Measure on the PSP after each step: heap map after a long session (Heaven, a battle, a floor change), largest free
run, load time, CPU in the reference scenes.

## Optional strip and CLUT packs for PSP testing

Generate both packs from the local ISO and put them next to the diagnostic EBOOT/PRX:

```text
python tools/psp_strips.py --static --out build/offline-ab/p4strips.bin
python tools/psp_clut.py --out build/offline-ab/p4clut.bin
python tools/psp_hw_debug.py --asset-packs build/offline-ab --out build/offline-ab/diagnostic
```

- (removed in b528) `p4_mesh_strip_pack=1` used shorter, verified joined strips for eligible static mesh caches and looks up
  strips for skin weight groups (`p4_strip_pack=1`). Missing groups continue to build strips on the PSP.
  Check `offline strips` for actual hits. Static meshes without a smaller joined strip, uncached geometry,
  and the separate clipping path keep their normal draw path.
- `p4_clut_pack=1` with `p4_clut32=1` uses precomputed palettes and indices for matching native RGBA32 textures.
  Exact textures can use CLUT4 or CLUT8. More than 256 colours uses lossy CLUT8 (Pillow is required to build
  the pack). Check `clut pack hit` and compare alpha edges, shadows and UI. The PSP still swizzles the copy
  and builds mip levels, and keeps the game's original raster for normal lock/write and fallback behaviour.
- `p4_clut_pack` defaults to `1` since b530 (the pack covers all 34 32-bit textures of the game). Set them before entering the test scene in a fresh run, then repeat from
  the same native save with one switch changed. Existing cached resources keep the mode they were built with.
  Measure first and repeated summons separately, and correlate the long frame with `SKINC`, `clut32 made`,
  `clut pack hit` and the model read. Test the two switches separately before testing both together.

## Static geometry pack (b530)

Step 3 of the order above, for the static lists. `p4static.bin` v3 since b533 (v2 at b530; v3 local entries are flat with 5650 colour, [static_pack_ge.md](static_pack_ge.md)) (tools/psp_static_pack.py) holds one group a disc file, keyed by the
file's path hash as port/files.c computes it. A geometry several files hold is copied into each group (pack 94 MB
instead of b451's 54 MB; largest group 1.15 MB). Meshes are no longer simplified (`--error 0`).

On the PSP ([static_pack_runtime.h](../port/static_pack_runtime.h)): ADXF_Open queues every opened file's hash; the
drawing thread reads that file's group in one read into one arena block during the load, checks and relocates every
entry once, and binds geometry to the loaded groups by its content key. A geometry drawn from the pack drops the static
list recorded for it; since b531 a whole pack draw is itself recorded once and replayed as one CALL, which the field's
direct path keeps ([render_pipeline.md](render_pipeline.md#b531-pack-geometry-as-recorded-lists-migration-step-1-static-world)). A group stays while it is drawn; it goes before a movie (queued again for after it) and, least
recently drawn first, when the arena has no room (only groups undrawn for 8 frames). Not covered (translucent,
MatFX, UV range, near-camera guard cuts, files with no entry): the static lists as before. A missing or b451 pack: the
static lists only, with one log line.

PPSSPP field-reload stress run (6 warps: Heaven, Junes, the field 63 corridor), b530:

| | pack off | b451 pack (per-geometry reads) | b530 groups |
|---|---|---|---|
| arena peak | 8121 KB, 164 refused | 6914 KB, 0 refused | 7113 KB, 0 refused |
| hitches over 50 ms | 71, 8.0 s | 101, 40.0 s (worst 6.6 s) | 61, 7.8 s |
| of them with list recording | 37, 1.9 s | 43, 1.5 s | 30, 1.3 s |

A group read: Heaven `F028_002.P01` 360 KB in 21 ms, corridor `F063_001.P01` 242 KB in 18 ms; 1.08 MB of groups held
at the end. Field 63: ~141 k pack draws per 256 frames, misses near 0. Heaven screenshot on/off (same build, route
f63.txt): differences only on animated characters and particles and faint quantization edges. Not yet on a PSP.

### Skins in the pack (b883 stage 1, b884 stage 2)

`p4static.bin` also holds the skinned models' GE packets (rows `SKIN`, tools/psp_skin_pack.py; the PSP's own builder
compiled for the host by tools/psp_skin_build.py). The PSP binds them in place ([skin_pack.h](../port/skin_pack.h)); its
builder stays as the fallback, with counters by reason.

- Stage 1: the same bytes as the PSP's builder. `--psp-strips` still makes this pack.
- Stage 2: the strips are cut again on the PC (tools/skin_strips.c: greedy, 160 random restarts, winding kept). Batches,
  groups and bone palettes do not change. Only opaque meshes with a vertex alpha of 255 and no blend tag; a group keeps
  its old strip when the new one is not shorter (7,679 of 59,216). Triangles per group are compared at the build.

Unique packets, stage 1 -> 2: vertices 4.69 -> 3.58 M (-24%), 90.8 -> 71.0 MB, 1,954,901 triangles in both. Pack 361.6 ->
313.7 MB. PSP, b884 light, 333 MHz, GE busy a frame: field 6/2 26.2 -> 25.15 ms, 7/2 16.65 -> 13.9, 8/1 29.0 -> 27.6, 9/4
25.35 -> 24.35. The frame period does not change where the CPU is the limit. Tank battle 578, menu: 24.8-25.2 -> 23.5 ms,
the camera not matched between the two runs.

### Without p4static.bin: made on the PSP

Prepare P4 always builds `p4static.bin` (a required artifact since b530, also in the developer update folder). If
the card has only the EBOOT, or a b451 pack, [static_build.h](../port/static_build.h) makes the same packets on the
PSP: a static geometry with no entry is converted when first drawn, at most `p4_static_build_us` (3 ms) of CPU a
frame; until its turn it is drawn the plain way without recording a static list. What is made belongs to the field
file opened last and is written at the next loading point (another field file, a movie) as
`static/<path hash>_<part>.bin`; on later visits those parts are read with the file like a group of the PC pack.
Geometry the packet cannot hold is saved as a refused row and not tried again.

PPSSPP stress run without the pack (6 warps, empty `static/`): first visits made Heaven 44 entries (+16 refused) in
120 ms of CPU, the corridor 55 (+22) in 45 ms, Junes 58 (+8) in 56 ms; parts written in 14-24 ms each at the next
load; later visits read them (Heaven 408 KB in 23 ms) and made at most one straggler. Arena peak 6671 KB, 0 refused;
60 hitches, 7.8 s (PC pack: 61, 7.8 s). Pack draws per 256 frames: Heaven ~12.8 k (PC pack 10.8 k), corridor ~152 k
(141 k). Heaven screenshot against the PC pack: only animated characters, particles and a few edge pixels differ.
