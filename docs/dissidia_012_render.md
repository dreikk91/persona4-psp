# Dissidia 012 as a rendering reference (2026-11-30)

Static reading only (Ghidra 12.1.2 + Allegrex, headless). Nothing was run or timed. Game: Dissidia 012 Duodecim USA
(ULUS10566); decrypted EBOOT SHA-256 `0bc8e779aad2814a3d1bd77346f69ca5e16665845ed053cd0ad44a9cbfaefe6d`.
Artifacts (ignored): `build/dissidia012/` — `eboot_named.c` (decomp, sceGe stubs and the sceGu functions renamed),
overlay decomps, `stubs_eboot.txt`, `gu_map.txt` (opcodes each sceGu function writes), Ghidra project, scripts.

The engine uses the stock static sceGu for frame/state and Sony's GMO/GIM runtime (0x0899a000-0x089bf000) for
models and textures; effects are game code. Addresses below are EBOOT addresses.

## Frame

- Two SEND lists of 0x58400 bytes, swapped by `+0x8c0` (`0886598c` start, `08865918` sceGuSendList). The GE runs
  list N while the CPU records N+1; no stall-address streaming. We have this (`p4_list_double`).
- Default framebuffer is **5551 + dither** (`0886603c`: draw buffers 0 / 0x44000, depth 0x88000, `GU_DITHER` only in
  this mode); 8888 is the alternative. The 16-bit mode is what leaves VRAM at 0xCC000 for the offscreen buffer:
  shadows and depth blur are switched off in 8888 (`DAT_09afee54 = 0`). Not for us: our 8888 alpha is the stencil
  (ge_frame.md).

## Models (GMO runtime)

- **Compiled at load** (`089b54e4`): every mesh becomes a sub-list ending in RET:
  `VTYPE 0x180, BASE/VADDR bbox, BBOX 8, BJUMP ->RET, VTYPE, BASE/VADDR, PRIM, PRIM, ... RET` — consecutive PRIMs
  without VADDR (auto-advance), bezier/spline prims supported. Same shape as our static_list prefix.
- **Draw** (`089b2de8`): dirty-bit state machine; emits only categories whose bits changed, then CALLs the mesh
  list. Material colour as GE state (0x55-0x58), texgen matrix (0x40/0x41, TMAP 0xC0), morph weights (0x2C),
  hardware skinning.
- **Fog and light are frame state** (`0886598c`, the scene's begin): `guFog` once, fog enabled, lights 0-3 off, the ambient
  light once. A map model with its own fog keeps the three words in one shared block that its lists CALL, and
  `0886bd70` (fog) and `0886c050` (ambient, only when it differs from the last one) write the new values into that
  block in place. No list is copied or built again for a changed value.
- **Bones written once, CALLed per palette**: in the shared mode each bone matrix is emitted as a 13-word block
  (BONENUM + 12 BONEDATA + RET) behind a JUMP; each submesh then loads its palette as `BONENUM slot; BASE; CALL
  block` = 3 words per slot instead of 13, and the matrix is multiplied once per bone, not once per slot.
  We keep a slot that already holds the bone (`p4_bone_direct`, skin.h) but rewrite 13 words when the slot differs;
  the pack fold (`e->pack`) is per skin geometry, so one block per bone would serve all of a geometry's batches.

## Textures (GIM)

- `0899c944` binds a GIM straight into the list: TMODE with the swizzle bit from the file, all levels (TBP/TBW0-7),
  TSIZE from log2, CMODE with **CLUT start/shift/mask** (palette variants and palette animation without new
  textures), TFLUSH.
- Animated GIMs: frame index modulo frame count picks the TBP; a second mode puts two frames in level 0 and 1 of the
  same size, apparently to cross-fade with the texture level (not confirmed: TEXLEVEL use not traced).

## Map

- `MAP::CullingTask` (`088935cc`, `08894b64`): VFPU sphere test against 6 planes (vdot/vcmp), then a box test,
  per chunk; result stored per chunk.
- `0886bb44`: when a chunk's visibility **changes**, the static map list is patched in place: every `CALL` after a
  `BASE` becomes NOP (top byte cleared) or back. Nothing is rebuilt per frame. Ours was `p4_static_gate` (NOP/JUMP
  gates, b442-b447): right picture, no gain, removed in b525.

## Effects

- **Soft screen-space shadows** (`08841218`, `08876330`, `088763b8`): every object draws its caster into a 5551
  buffer at screen size (clear 0x13 = colour+stencil+fast); characters then write stencil 0x80. Apply: downsample to
  half size in 4 stripes (120->60 px, bilinear), draw back in 4 stripes upscaled (bilinear = soft edge) with
  **colour test NOTEQUAL 0 (empty texels cost no blend)**, blend REVERSE_SUBTRACT FIX 0x3F3F3F / 0xFFFFFF (darken),
  stencil NOTEQUAL 0x80 (no shadow on the characters). The caster is traced under "Follow-up", item 8.
- **Depth blur / DoF** (`08861208`): a 256-entry CLUT maps depth to focus (`n f / (d^2 (f-n) + n)`, near/far
  ranges); depth is read as a T16 texture at `0x88000 + 0x200000` (linear mirror; 8888 would be +0x600000) with
  CLUT shift 8 mask 0xFF. Colour downsampled 480x272 -> 256x128 (three offset copies at alpha 0x80/0x55 = box
  blur) -> 128x64 -> 64x32, back up with blending, composited in 4 stripes of 120 px.
- **Sepia / colour filter** (`08875b40`): colour matrix in GE passes (luma weights 0.2989/0.5866/0.1145, YCbCr
  1.402/1.772), framebuffer as texture.

Already present in the port: double lists, BBOX/BJUMP static lists, CALL replays, striped clears, GE skinning,
material as GE state.

## Follow-up (b568, 2026-11-30)

Counts below are from PPSSPP routes with build b568 (`battle_b177.txt`, `f63.txt` = Heaven); counts, not timings.
No PSP was connected: every timing question is in `tools/psp_b569_ab.sh` (it replaced b568's script).

1. **State categories.** Dissidia's dirty bits exist because it emits state per draw. Ours mostly does not: in
   Heaven 162 world entries a frame are a direct CALL of a recorded list (state inside) and ~29 take the body;
   skins replay one list per character. The state cache saw 9 mesh modes a frame, libpspgu ~365 calls a frame
   (`gu census`). Lighting is already one category (`bind_ge_light_body`: a 13-word key). Ceiling well under
   0.1 ms: not pursued. Prior: `p4_state_call` (state blocks as CALLs) was +0.45 ms CPU and removed in b525.
2. **Bone blocks.** New census line `skin list bone blocks`: replays write about twice as many blocks as there are
   distinct bones (Heaven 647 a frame for 268 bones, battle 377 for 208). One block per bone + `BONENUM; BASE;
   CALL` per slot would save ~380 folds and 12-word writes a frame (~18 KB of cached writes, est. tens of
   microseconds), cost the GE a CALL/RET and 4 more words per slot, and needs `sk_keep` to accept CALLs; depth is
   fine (skin list level 1, block level 2, the block must not CALL). The estimate alone decides nothing: built as
   `p4_bone_blocks` in b569 (below), to be measured.
3. **World culling.** Same scheme as ours: GE-native lists carry a BBOX/BJUMP prefix (`p4_ge_compile`, b436), world
   direct entries keep their sphere and frustum result while the camera stays (b454). Dissidia's NOP patching is
   our removed `p4_static_gate` (no gain). The difference that matters is the guard band: Dissidia's maps need
   none, ours costs ~9 ms CPU but `p4_guard_clip 0` smears the cloud sea and holes the arena (perf_status.md
   b432-b447), so it stays. Open candidate there is unchanged: offline cut packets / reVC-style triangle cells.
4. **Empty texels.** The capsule mask is cleared to alpha 0 and the projected quad blended over its whole bounds.
   `p4_capsule_atest 1` (b568, off) adds alpha test GREATER 0 to that quad: same picture (PPSSPP battle checked),
   GE effect to be measured. The game's own camera textures go through `draw_tested`, which already alpha-tests.
5. **Morphing.** There is no CPU morphing: every 3D path takes morph target 0 only. Disc scan (all CVM geometry
   chunks, raw only): 1 of 28,027 has more than one target (76 vertices, 2 targets, `FIELD/PACK/F008_001.P01`);
   b540 met a 174-vertex morphing piece on Heaven floor 9 that the raw scan misses (packed floors). New census line
   `morph per 256 frames` (+ the first atomics away from target 0); none in the battle and Heaven routes. If one
   shows up animated, GE MORPHWEIGHT (2 targets interleaved per vertex, weights per draw) is the zero-CPU fix.
6. **CPU/GE scheduling.** `p4_list_double` is on since b400 (the Dissidia frame). Where the GE idles is what
   `p4_timeline` (b363) logs; it was never taken on a PSP (PPSSPP ends lists on vblanks): arm in the b568 script.
7. **Depth as CLUT.** Technique: depth buffer read as a T16 texture through the linear mirror (8888 frame: depth
   address + 0x600000; 16-bit frame: + 0x200000), CLUT mode with shift 8 / mask 0xFF so the depth's high byte
   indexes a 256-entry CLUT that holds any curve (fog density, focus); draw it as full-screen sprites in 64-pixel
   stripes with blending. Per pixel and any curve, at the cost of a full-screen pass. TV-world fog is already GE
   fog (`bind_fog`, b322-b339; per vertex, like the PS2 GS), and visual_issues.md lists no open effect that reads
   depth, so nothing uses it now. Our depth is 16-bit, so the 8-bit index loses the low byte (fine for fog).
8. **Dissidia's shadow caster.** Every character (vtable `+0x4C` = `08839d84`) draws 7 ellipsoids from a fixed
   bone-pair table (`089c7fec`: pairs 0-4, 1-5, 4-2, 5-3, 2-3, 8-14, 9-15, radius 0.25-0.4, strength 0.4-0.6),
   each placed at the pair's midpoint and stretched by the horizontal distance; no skeleton: one blob. The ellipsoid
   is a prebuilt s16 sphere (3 LODs) drawn as a **stencil volume against the scene depth** (`08876634`: both faces,
   stencil ZFAIL REPLACE 0x80 with only the stencil bit written, then the faces again with NOTEQUAL and zpass
   ZERO, colour = strength into the 5551 shadow buffer). Per ellipsoid the CPU writes one world matrix and 4 draws.
   The material attribute `SHADOWOFF` (GMO, `089b54e4`) sets a material bit that selects stencil 0 or 0x80, so
   surfaces opt out of receiving shadows. Ours: ~55 capsules per character (56,576 segments over 1,024 shadow
   draws in the battle route; rigs fit 46-60 pieces), fans built on the CPU into a 128x128 mask, projected on a
   floor quad; we cannot borrow the scene stencil (our 8888 alpha is the PS2 stencil). The usable lesson is the
   count: 7 pieces make a convincing PSP shadow. A cap on fitted pieces per skinned rig (merge the smallest into
   their parent) would cut fan fill (0.68 ms) and capsule work (0.65 ms, b552) roughly by the ratio, at the cost of
   a blobbier outline: the user's call; built as an experiment in b569 (below).

## b569 experiments (2026-11-30, PSP A/B pending: `sh tools/psp_b569_ab.sh 3` in a battle)

All off by default; the base arm is b568's paths. PPSSPP checked pictures and counts only.

- **`p4_bone_blocks`** ([skin.h](../port/skin.h), `sk_blocks`): a skin list keeps one 13-word block per distinct
  bone (12 BONE_MATRIX_DATA + RET) behind its RET; each slot becomes `BONE_MATRIX_NUMBER; BASE; CALL block`. A
  replay writes each bone once and writes back only the block area. Refused when an address word in the list is not
  right after a BASE; not taken while a static or skin list is being recorded (those are CALLed themselves; the GE
  nests two deep). `gu_object_stack_depth` is not that test: the pipeline gate holds it at 1 for whole frames (the
  first b569 build used it and every replay fell back). PPSSPP: battle 96,512 -> 53,248 blocks per 256 frames,
  Heaven 165,632 -> 68,608; 0 refused, 0 nested; characters drawn right.
- **`p4_capsule_ellipse`** ([shadow_capsules.h](../port/shadow_capsules.h)): every piece as one prebuilt s16 unit
  disc (18-vertex fan in .rodata) placed by a model matrix (axis along the piece: half length + radius; across: the
  radius) under the silhouettes' world-x/z-to-mask view; 16 list words a piece, no rim vertices, no arc test. Same
  mask, alpha test of the stencil, projection. Ellipse, not stadium: thinner towards the ends.
- **`p4_capsule_max` N**: a skinned rig draws its N most important pieces. Ranked once when the rig is fitted:
  (length + 2 radius) x radius in bind space, x4 for pieces reaching the lowest 10% of the model (feet). Rigid
  attachments keep one capsule each. Arms 7, 12, 16 with fans and 12 with ellipses.
- **Timeline first**: the script starts with `p4_timeline 64` for the base and the all-in arm and prints the median
  first draw / present / gate / GE done / shown, the GE's time after the CPU let it run, and the gate's wait.

