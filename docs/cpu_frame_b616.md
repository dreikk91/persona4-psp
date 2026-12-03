# The tank battle's CPU frame, b616-b628 (2026-12-03)

Real PSP at 333 MHz over PSPLink, unprofiled unless said, interleaved arms in one boot (every second round reversed),
`p4_hitch_ms` 0. Tank battle = battle 578 (arena F240) with the command menu held. Starting point b604, profiled: OT node
0x109 (whole clumps: the party and the tank enemy, 48 atomics) 8.4 ms with 12,500 i-cache misses; per atomic the whole
RenderWare body ran, and its ~8.5 KB of code for a list hit evicted itself for the next atomic.

## What changed, by switch (all on by default since b628 unless said)

| Switch | Build | What | Tank battle |
|---|---|---|---|
| `p4_env_list` 3 | b616 | MatFX env-mapped rigid atomics: bit 1 the base draw from a static list (float positions, no s8/s16 compile), bit 2 the env pass as a recorded list over its own vertex copy, coordinates by the GE | 41.67 -> 37.58 ms (1: -1.41, 2: -2.61) |
| `p4_clump_direct` 1 | b617, b621 | `K_Clump_RenderAtomicIfVisibleCb` (OT node 9) through world_direct.h's learned entries: one CALL per atomic, the env list after it | -1.3 ms on top |
| `p4_skin_sane_vfpu` 1 | b619 | the skeleton's sanity test (finite, below 1e7) as one VFPU pass instead of 12 FPU compares a bone | -0.51 ms |
| `p4_static_slotless` 1 | b619 | a static list refused because its meshes are not cached yet is not split into a list a mesh at once (it was, with retries 256 -> 8192 frames: 14 of the tank's 18 env atomics) | in the totals |
| `p4_world_learn_out` 0 | b555, b618 | kept off: tank -0.2 / +0.2 ms in two runs, Heaven and Junes 0 | |

Same boot, b621, all these off against on: tank 41.42 -> 34.06 ms (24 -> 29 FPS); Heaven CPU 29.6 -> 27.9 ms (the frame is
held at 33.9 by vsync); Junes CPU 34.8 -> 34.0 ms, frame 35.8 -> 36.0 (GE-bound there: the GE wait took the difference).

### The env pass on the GE (b616)

The CPU pass (`matfx_env_pass`) computes u, v = 0.5 + 0.5 x normalize(R n) with R = model x the camera's view matrix; that
matrix holds the view window's scale, so R is not a rotation (why b591's texture-matrix version was wrong: the GE normalizes
before that matrix). The GE's environment-map mode (TMAP 2) computes (1 + L . N) / 2 with N the normal through the WORLD
matrix, normalized after it. With WORLD = model x view, VIEW = identity and lights 2 and 3 at x and y (the port's own lights
use light 0 only), that is the same formula. The vertices (colour = prelight x material x coefficient, s16 normal, float
position, in drawing order) are copied once per geometry; the list holds the state, the texture and the PRIMs.

The position goes through another float24 matrix chain than the base draw's. A mesh whose base writes depth everywhere
(material, vertex and texel alpha 255) is drawn `p4_env_bias` (4) depth units nearer with depth write off (b627, from the
audit: b616 wrote the biased depth); one whose base may leave depth out (the umbrella's RGB_ONLY canopy) writes depth, as the
PS2 does, without the bias.

Pictures (animation frozen, the battle's grain has several random phases, the shots matched by phase): base against env lists
48 pixels differ on the tank (max 50/255), bias 0: 84. b621, new paths against old in one freeze: 328 differing pixels, less
than two old-path shots differ from each other (442, the animated UI).

### Clump direct (b617-b621)

The callback keeps a WdEntry per atomic (256 slots, heap). The pass keys (render and Sky state, camera, lights) are taken
again when the clump changes, when anything wrote to the display list since the last atomic, or when the render state changed
(`sl_state_seq`, b621). Skinned atomics, shadow and camera-texture passes take the body at once; an atomic that could not be
learned waits 8 frames before it is watched again. Material keys (and the env materials) are checked every frame: a hit enemy
flashes through its material colours.

**Bug found in b621:** b617-b619 drew directly also on skipped ticks; `func_003be9f0` returns at once on those, and the direct
path did not pass through it, so GE words were written on ticks nobody shows. The b617-b619 clump numbers include that; b621
measured again (above).

**Too many atomics for the table (b632):** warp-entered field 63 draws ~970 clump atomics a frame; with 256 slots every
entry was evicted before its next use (279,040 evictions per 256 frames) and every atomic paid the watch for nothing: 217.5 ms
against 188.5 with the path off (b627, same boot). b632: a frame that evicts more than 32 entries turns the path off for 128
frames. PSP b632, same boot: field 63 198.6 ms on, 197.6 off; tank battle 34.4 on, 37.3 off (no rest, no eviction there).
Field 63 entered by the launcher's warp runs at ~5 FPS with every switch (b531 note; entered by walking it runs at 30 FPS,
the user's observation): a stress case, not a benchmark.

### Bone sanity test (b619)

`bones_sane_vfpu`: vabs and vmax over all bones; vmax orders by bits when an operand is NaN or infinite, so a NaN ends as the
largest. Negative test on the PSP: `p4_probe_bind_pose` 3 (a parked bone, 2e7) and 4 (NaN): 1792 checks each, 0 differences
from the scalar loop, every bad skeleton found.

## Remaining in OT 0x109 and linkOt

- Skinned party members: ~9 bodies a frame at ~250 us each (bones, skin list replay). Not changed.
- linkOt (`resrcMngRenderTask`, 3.1 ms profiled in b604): ~90% of it is `mdlAdvanceModel` (animation advance: `aadv` 1.04 M
  cycles, of them `alayer` 0.64 M, `kadd` 0.6 M) and effect updates; the OT appends themselves are small. Not a render cost:
  it needs the animation work (anim tracks), not caching.

## The audit (2026-12-03)

An independent review of the uncommitted b605-b616 code. Confirmed and fixed in b627: dangling CALLs into a freed eDRAM copy
(`vp_epoch` in the list key), skin copies kept after their switch, the double group upload and its `vram_bad` path, the env
list's key (modulate, primitive type, texture), its vertex count with zero coefficients, the biased depth write, a missing
list-room check (also on the world-packet path, which had none), the base list's float positions kept by flag per list
(`envb`; in `sl_bits` it would have broken the direct path). Already obsolete: the 128-row texture table (gone in b618).
Not a problem: video.c's start code copy (PPSSPP only, a buffer copied onto itself) and its line ends (LF in git). Kept as it
is: the env pass's guard band (the CPU pass never cut either; such triangles go to the GE whole).
