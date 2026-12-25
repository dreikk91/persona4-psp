# World rendering while the party moves (b740-b743, 2026-12-05)

Branch `perf-world-move` (from `perf-collision`). Question: why does the world cost so much more CPU while the party
runs, even where the camera seems still, and how can rendering stay cheap when the camera changes every frame?
Collision is covered in [collision_perf.md](collision_perf.md) (~17-20 % of the extra CPU in Heaven field 28).

All numbers: PSP, 333 MHz, character lighting off, PSPLink build, routes replayed by `p4_route_go`
(`tools/routes/side_lr.txt`, L/R 1.2 s each). Scenes reloaded with `floor 110` (Heaven field 28 room 2) or `floor 1`
(Heaven entrance, field 20 room 1) before every arm. Profiled = thread profiler on (`profmode t`); compare profiled
numbers only with profiled ones.

## 1. Instruments (b740, `p4_move_census`, profiling builds)

- `move census camera P`: per camera, frames whose view (rows, position, near, far) differs from that camera's
  previous frame, the largest position step and the largest change of a rotation element.
- `move census guard misses`: each guard-result miss against the key its slot kept: no key, model changed, camera
  changed, other.
- `move census asl 0/1`: every `sl_try` call by outcome (hit, kept, refused-guard, refused-other, view-moved,
  not-inside, unseen, waiting, drawn-other, not-tried) with calls and cycles; `move census asl geometry`: the
  costliest geometries. Caveat: "waiting" also holds recordings that `sl_guard_refused` did not count; the existing
  `static record time` line is the reliable total of recording time.

## 2. What happens while running

Heaven field 28, running sideways (b740/b741, profiled, per 256 frames unless noted):

- The main camera's view changed in **254 of 256 frames**: it follows the party (position up to 6.4 units a frame,
  rotation changes ~1e-5, i.e. float noise). "Stationary camera" is not stationary for the renderer.
- Guard-result misses: 5120 camera changed, 0 model, 0 other.
- Every atomic whose sphere crosses the guard band (~10 a frame here) is drawn through the CPU guard path; its cut
  triangles depend on the view, so its prepared (static) list was refused while recording (guard result not ready:
  a result is stored on the second sighting of a key) and retried every 2 frames (b288 `retry = cache_frame + 2`).
- `static record time`: **3.4 ms a frame** (unprofiled us) spent recording lists that were thrown away; entrance
  **5.7 ms**. Census: refused-guard recordings 2432 calls, 310 M cycles (~127 k a call, a plain body draw ~64 k).

Heaven entrance (field 20 room 1) is the worst place: standing 13.3 M cycles a frame, running 30.6 M; `asl` 0.44 ->
9.0 M. The guarded pieces are large (v2717 t1456, v2344 t1280, v2040 t1106, v1758 t960, v1020 t580 "spot_LT01").

Not the cause: extra game ticks (the skipped-tick rows are small), a change of the visible set (atomic and wpass call
counts equal standing/running), model matrices (0 model misses in field 28; 1020 per 256 frames at the entrance,
moving props), cache keys other than the view.

## 3. Fix 1: do not record while the view moves (`p4_sl_guard_still`, b741-b742; on since b775; since b900 part of `p4_list_still`)

An entry refused for SL_WHY_GUARD records again only after its view (model + camera + guard options, the guard
result's key) was the same in N frames running (1: 3 frames; N > 2: N frames). Drawing is unchanged (the same body
draw the waiting frames already used), so the picture cannot change; only the recording schedule does.

| Arm (profiled) | still 0 frame | still 1 frame | asl 0 -> 1 | memory stall 0 -> 1 |
|---|---|---|---|---|
| Heaven sideways, pair 1 | 18.58 M (63.8 ms) | 15.81 M (53.6 ms) | 3.48 -> 0.84 M | 1.67 -> 1.07 M |
| Heaven sideways, pair 2 | 61.3 ms | 53.5 ms | | |
| Entrance sideways, pair 1 | 29.90 M (100.4 ms) | 21.50 M (72.0 ms) | 8.63 -> 1.19 M | 3.90 -> 1.57 M |
| Entrance sideways, pair 2 | 100.2 ms | 71.1 ms | | |

Unprofiled (b741, frame ms, overlay FPS x10):

| Arm | still 0 | still 1 |
|---|---|---|
| Heaven sideways | 47.35 (213-216), 42.41 (246-251) | 41.73 (222-236), 59.25 (147-177, see below) |
| Entrance sideways | 63.28 (138-170), 72.88 (118-164) | 55.62 (177-190), 55.07 (177-190) |
| Junes sideways | 39.35, 39.67 | 38.62 |

The 59.25 ms arm: the camera rested ~3 frames at a route turn, the big guarded pieces were recorded (keep 474 ms
per 256 frames, **worst frame 199 ms**) and dropped when the walk went on. b742 makes the stillness pokeable (N
frames) to keep a turn from recording; to be measured. GE busy at the entrance is ~34 ms whatever the CPU does:
30 FPS there also needs less GE work.

## 4. Answers to the review questions

- **Why two frames before a guard result is stored?** `guard_result_store` notes a new key and stores the buffers only
  when the key comes back: a moving camera costs no `memalign`, copy and write-back for a result nobody reads.
  Storing at once would add that work to every guarded mesh every frame and never hit while the view changes.
- **CPU on unsuccessful list attempts:** 3.4 ms (field 28) / 5.7 ms (entrance) a frame of recording time
  (unprofiled); profiled 1.21 M cycles a frame in refused recordings in field 28, ~8 M at the entrance including the
  frames after them. `p4_sl_guard_still` removes almost all of it.
- **Why one guard miss refuses the whole atomic's list:** a list is one recorded block of GE words; the cut triangles
  live in this frame's temporary buffers, so `sl_guard_unowned` marks the recording bad. The atomic then takes the
  body path; the camera-independent meshes and chunks are not kept apart.
- **Camera-independent data:** vertex data is already cached (mesh slots, packs); what runs per frame is the chunk
  classification and the per-mesh draw. See section 6 for the parts.
- **Reusing classification across small moves:** the camera translates (rotation ~1e-5), so a chunk whose distance
  to every guard plane exceeds the accumulated movement keeps its class. Upper bound of the gain: `gclass` + `gloop`
  (0.65 M field 28, 1.9 M entrance, profiled). Section 6's bound removes the need for most of it instead.
- **Vertices transformed twice:** yes, by construction: `gclass` transforms each vertex of a guarded mesh to clip
  space on the CPU (VFPU, codes written to `guard_code` and read again by the loop), and the GE transforms it again.

## 5. RenderWare Sky2 (PS2) and what Persona 4 ships

Sources: `rwsdk/driver/sky2/Rw_VU1/*.vu` and `batristclip.vu` of rwsdk-v3.1-ps2 (read, not copied).

- **Pipeline choice:** one VU1 program per pipeline; `RpSkySelectTrueTSClipper/TLClipper(1)` (Persona 4 calls both,
  kwln 00100e30) choose the *Clip* expanders (true clipping) over the *Cull* expanders (a triangle with any vertex
  outside the band is dropped: `GTS_CullExpander`, FCAND 0x03ffff). The CPU picks per atomic from the bounding
  sphere whether the clipping program is needed at all.
- **Streaming:** strips are read sequentially; each new vertex is transformed once (4 FMAC), z-mapped, and `CLIPw`
  pushes its 6 plane bits into the hardware clip-flag register, which keeps the last 4 vertices (24 bits).
- **Per triangle, one instruction:** `FCAND 0xffffff` = 0 -> all three inside, emit (TSEFullTrig); `FCOR` with a
  plane's mask -> all three outside one plane, reject (TSEFullClip). Only the rest is clipped.
- **Planes skipped:** before each plane (Zmin, Zmax, y = -z, y = z, then x) `FCAND` with that plane's 3-vertex mask
  (0x820820, 0x410410, 0x208208, 0x104104, ...) skips planes no vertex crosses.
- **Clipping:** Sutherland-Hodgman on a small ring in VU memory; for each new vertex only the position and a
  3-component barycentric "interpolator" are interpolated; uv and colour are rebuilt once at the end
  (`TSEMetaFormer`) from the interpolator. The clipped polygon is appended as a new strip inside the output strip
  (degenerate vertices), the rest of the strip is not rebuilt.
- **Memory:** everything in VU1 registers and its 16 KB data memory, double-buffered by DMA; nothing goes back to
  main memory.
- **Persona 4 retail (SLUS_217.82):** the per-plane masks (0x7df7df, 0x820820, 0x410410, 0xbefbef, 0x3cf3cf, 0x208208,
  0xdf7df7, 0x104104, 0x1c71c7, 0xefbefb) occur as FCAND/FCOR immediates in ~37 microcode blocks (file offsets
  0x437130-0x6044f8): the same true-clipper algorithm in every pipeline variant (generic, skinned, MatFX, the game's
  own).

Why it was cheap: on the PS2 the clip test is a by-product of the transform VU1 must do anyway (one `CLIPw` per
vertex, one `FCAND` per triangle, in registers). On the PSP the transform is the GE's and gives the CPU no clip
result: every CPU classification is extra work - the second transform, written to memory and read back.

## 6. The PSP's own clipping, and a bound that removes most runtime classification

GE behaviour as measured on hardware by the PPSSPP team (psp-developer skill, references/ge-arithmetic.md): the GE
clips at the near plane itself and the removed vertices do not count; a primitive is dropped whole only when a
remaining vertex lands outside the 0..4096 screen window; a primitive taller than ~2730 px misrenders. The port
already lets the GE take the near plane (`p4_guard_gnear 1`); the CPU guard is only for the side planes.

So a geometry whose triangles are all short enough can never be dropped while any part of it is visible, at any
camera position: for a visible point P and a kept point Q of the same triangle, x_Q/w_Q <= 1 + L(1 + sx)/near. b743
`p4_guard_safe` (off) sends a geometry uncut when its longest edge (times its model scale) is at most
L_safe = min(4.5 near/(1 + sx), 8.5 near/(1 + sy)) (|x/w| <= 5.5, |y/w| <= 9.5: inside the window, span < 2640 px),
computed from the live camera. Such a geometry needs no classification, no view-dependent list, and keeps its
prepared list while the camera moves. The census counts how many guarded geometries pass, with the switch off too.

Where the guarded draw goes today (entrance, running, still 1, profiled per frame): `mgdraw` 2.75 M = loop over
8-triangle chunks `gloop` 1.39 M, submit `gsub` 0.60 M, classification `gclass` 0.53 M, the cut `gclip` 0.17 M. Per
256 frames: chunks inside 297,970, partial 95,952 (~3,000 triangles tested one by one a frame), culled 300,489; cut
triangles only ~23 a frame, all of them in two geometries (`f020_001_spot_LT01` v1020 t580, longest edge 2857;
`f020_001_effect_01` v756 t1152, longest edge 883). The general path around it (RenderWare's body) is small
(`mhit` - `mgdraw` ~0.1 M). Classification and the chunk loop are the cost, not the cut and not the body.

## 7. Streaming VFPU classifier (assessment, not built)

RenderWare's scheme ported to the CPU would transform each vertex once in VFPU registers, keep the last two codes, and
emit drawable ranges, clipping only crossing triangles. It would shorten `gclass` + `gloop` (1.9 M at the entrance),
but it is still a second transform of every vertex of a guarded mesh on a CPU that is already the bottleneck. The
bound of section 6 removes the work for every geometry with short edges; a streaming classifier is worth building
only for what stays guarded after it (long-edged pieces such as the spot beams and the cloud sea). Strips versus the
indexed path: compiled static lists are already strips (`p4_ge_strips`); the guarded path is indexed and would lose
nothing by staying so for the few pieces left.

## 8. Results of b743

PENDING
