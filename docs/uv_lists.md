# UV-transformed atomics as prepared lists (b848-b855, `p4_uv_list`)

## Problem

An atomic whose material has an RpMatFX UV transform or an RpUVAnim matrix (`matfx_uv_matrix`) skipped every prepared
path in `atomic_render_body` (`uv_anim`): no static list, no world packet, no instance batch. The field's direct path
(world_direct.h) could not learn it either ("world direct not kept: none", `sp_why` 98), so RenderWare's body and the
plain mesh path drew it every frame, at about 300-450 us an atomic whatever its size.

PSP b848, Heaven bridge run, unprofiled: 19 such atomics a frame, 7.1 ms of body time a frame. `p4_uv_anim 0`, which
ignores the transforms (wrong picture), gave the upper bound: CPU 41.9 -> 36.5 ms.

## What b848-b855 do

The approach follows Xenosaga's PSP renderer: the mesh and its GE words are made once, and per frame only the state
that changes is written.

- Recording (sl_draw, the pack's whole list and world keep): with `sl_uv_on`, a UV material sends 4 marker words
  (USCALE arg `0xff80nn`, nn its index; VSCALE/UOFFSET/VOFFSET `0xff8000`). These are -inf/NaN patterns, never a real
  scale. `sl_uv_sites` finds them in the finished list, after flatten, compile and the copy.
- Per frame:
  - Static and pack lists are registered in `sl_uv_reg`. `sl_uv_frame` (begin_frame) rewrites their words from the
    live matrix through the uncached view.
  - World keep copies are patched at each replay (`wk_uv`, also in the batch and fast paths), with the other per-frame
    CALL words before the writeback.
- World packets hold u16 UVs with their own decode (`P4StaticHeader.uv`). The transform is composed with the decode:
  scale x decode scale, scale x decode offset + offset. The live packet draw composes the same way in
  draw_mesh_vertices (`draw_uv_decode`).
- A rotating transform is not handled: such geometry goes to RenderWare's body (`sp_why` 17). A list whose transform
  starts rotating is dropped.
- world_direct.h relearns entries when `p4_uv_list` changes (`wd_bits_of`). A whole world packet left without a pack
  list, and one culled by its box, are kept as WD_PACK instead of taking the body (b854).

The report line is `uv lists N: live, kept, refused, dropped (rotation), frame writes, world keep copies, offsets moved`.
"offsets moved" counts writes that changed a UV offset, which shows the animation is live (b855 Heaven: 3402 of 4352).

## Measurements (PSP, 333 MHz, unprofiled CPU ms, `p4_uv_list` 1 vs 0 in one boot)

| Scene | 1 | 0 |
|---|---|---|
| Heaven bridge run (b853) | 36.6 / 36.2 | 40.9 / 41.0 |
| Heaven bridge run (b854) | 36.6 / 35.9 | 40.3 / 40.6 |
| Heaven standing (b854) | 34.1 | 34.9 |
| Junes West Entrance (b854) | 29.5 / 29.6 | 29.5 / 29.5 |
| Tank battle 578 (b854) | 35.3 / 35.2 | 36.4 / 36.4 |

The Heaven drawn tick went from 38.5 to 34.9 ms (hwtick). Profiled drawn tick (`p4_prof_tree`, b845 vs b855): 41.5 ->
37.7 ms; guard band and plain meshes 5.2 -> 1.4 ms, I-cache misses -14%. The pictures match the off arm apart from the
film grain (b851 shots).

## Left

- Heaven: 4 GE-skinned scenery atomics (v1760-v2731, 8-10 meshes, lit) still take the body: about 0.45 ms each,
  1.7 ms a frame. Junes has 3 of them.
- A geometry that is not in the pack, crosses the guard band and has a UV transform waits for a still view, as other
  guard lists do.
