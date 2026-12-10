# Field collision on the PSP (b730-b734, 2026-12-05)

Question: Heaven field 28 drops from 30 to ~21 FPS while the party runs, even with the camera still. Is the field
collision the cause, and can it be made cheaper without changing what the game sees?

Short answer: collision is a real but secondary part (~17-20 % of the extra CPU of running in Heaven field 28; less in
Junes and on the 9th floor). The old grid subset (`p4_col_grid 1`, b467-b540) was disabled after the party fell through
the 9th floor; the cause is found (RpCollision trees), the fixed subset (`p4_col_grid 2`) gives RW's exact results and
saves ~0.4-0.5 M cycles a running frame (~1 ms). The larger part of the slowdown is in the world rendering: see
[world_move.md](world_move.md) (next task).

All numbers: PSP, 333 MHz, character lighting off, PSPLink build (hwdbg), routes replayed by `p4_route_go`
(`tools/routes/side_lr.txt`: L/R 1.2 s each for 47 s, net zero; `tools/routes/heaven_bridge_x2.txt`: the recorded bridge run
twice). Heaven = floor 110 reloaded before every arm (field 28 room 2), 9th floor = floor 109 (field 44 room 0), Junes
West Entrance = field 9 room 4. Session scripts in the session folder: `colbase.sh`, `colcheck.sh`, `s730..s734.sh`.

## 1. Baseline (b730 = b720 + collision census, unprofiled)

| Scene | Frame ms | FPS on screen | CPU ms | GE busy ms | atomic queries / frame |
|---|---|---|---|---|---|
| Heaven, standing | 34.3 | 29-30 | 29.8 | 24.5 | 0 |
| Heaven, running sideways | 47.9 | 21 | 47.5 | 25.4 | 60 |
| Heaven, bridge run (camera moves) | 43.3 | 21-23 | 42.5 | 24.7 | 77 |
| 9th floor, standing | 33.4 | 30 | 17.4 | 11.8 | 5 |
| 9th floor, running sideways | 34.0 | 30 | 23.3 | 12.0 | 20 |
| Junes, standing | 37.5 | 26 | 36.2 | 28.4 | 4.5 |
| Junes, running sideways | 38.5 | 26-28 | 37.8 | 28.2 | 13 |

The drop is CPU only (GE busy unchanged, measured with `p4_ge_prof 1`) and large only in Heaven field 28.

## 2. Where the running frame goes (profiled, b732, per drawn frame, kcycles)

| Arm | frame | wpass | atomic | asl | mesh | qmodel | cwall | cfloor | catom | cbox | cgrid | crw |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Heaven standing | 11169 | 3355 | 2075 | 667 | 48 | 2847 | 0 | 0 | 0 | 0 | 0 | 0 |
| Heaven sideways, grid 0 | 17693 | 6905 | 5640 | 3209 | 1006 | 3428 | 908 | 215 | 907 | 99 | 0 | 0 |
| Heaven sideways, grid 2 | 17233 | 6880 | 5614 | 3204 | 973 | 3433 | 617 | 137 | 558 | 95 | 258 | 118 |
| Heaven bridge, grid 0 | 16412 | 6105 | 4906 | 1721 | 1962 | 3185 | 1095 | 228 | 1064 | 125 | 0 | 0 |
| Heaven bridge, grid 2 | 15633 | 6023 | 4862 | 1526 | 2123 | 3156 | 670 | 135 | 584 | 107 | 208 | 104 |
| 9th floor sideways, grid 0 | 9504 | 3135 | 2503 | 855 | 893 | 1294 | 268 | 55 | 204 | 41 | 0 | 0 |
| Junes sideways, grid 0 | 13768 | 4438 | 4059 | 690 | 689 | 1449 | 278 | 71 | 349 | 38 | 0 | 0 |
| Junes sideways, grid 2 | 13770 | 4445 | 4069 | 688 | 691 | 1453 | 273 | 69 | 344 | 38 | 0 | 0 |

(Sections nest: `cwall` = the three sphere sweeps (FldFrame_RaycastFieldWorlds), `cfloor` = the floor ray, `catom` =
RpAtomicForAllIntersections inside them, `cbox` the box skip, `cgrid` the subset (it contains `crw`, RW over the subset).)

Heaven standing -> sideways: +6.5 M cycles. Collision (`cwall` + `cfloor`) 1.12 M of it (17 %), the world passes
(`wpass`) +3.55 M, of it the prepared-list attempts (`asl`) +2.54 M, animation (`qmodel`) +0.58 M. Collision is not the
main cause.

## 3. The collision work in Heaven field 28

b730 census (`collision passed by kind`): every atomic a running query reaches in field 28 is **flat** (no RpCollision
tree), ~290 triangles each, ~13 a frame: RW's 00392a50 / 00392650 test all ~3,900 triangles a frame one by one. Junes'
pieces are ~28 triangles; on the 9th floor 15-20 % of the reached atomics have a tree (and ~66 triangles).

## 4. Root cause of the b539 grid failure (p4_col_grid 1)

RenderWare keeps an RpCollision tree for some geometries (plugin data at the offset stored in retail 0x7646BC). With a
tree, RpAtomicForAllIntersections walks the tree (00393900 sphere, 00392bf0 line): a leaf names a range of triangle
numbers **of the original array**, mapped through the tree's optional index table, and reads `g->triangles[n]`. The
b467 subset swapped `g->triangles` for its own short array for the call: RW then read other triangles, or past the
end of the subset, and missed the floor or the wall. Without a tree RW walks `g->triangles[0..n-1]` (00392a50,
00392650), and there the subset is exactly RW's walk minus triangles it cannot report.

Confirmed on the PSP (b733, 9th floor, `p4_col_grid_min 16` so the floor's 66-triangle tree pieces get grids, check mode):

| Arm | subset calls / 256 frames | differences |
|---|---|---|
| mode 1, route A | 2184 | 18, all `tree 0xabdae70` (v77 t66), "RW 1, subset 0; grid built now: still differs" |
| mode 1, route B | 2883 | 1109 |
| mode 2, route A | 1794 | 0 |
| mode 2, route B | 980 | 0 |

The signature (RW finds 1 triangle, the subset 0, a fresh grid does not help, sphere and line queries) is the b539
report's. Spatial partitioning itself was never the problem.

## 5. What changed (branch perf-collision)

- b730: census of passed atomics (tree / flat, their triangles, lines), the tree pointer in the check log.
- `p4_col_grid 2`: the subset only for geometries without a tree (mode 1 kept as it was).
- b731: the grid is built at the first query that reaches the atomic's box (b730 built none when the switch was poked
  after the scene had loaded), timed in `cgrid`.
- b732 `p4_col_plane` (1): per-triangle world plane, a triangle whose plane the sphere (or both segment ends) cannot
  reach is left out. Measured: no gain (each query reaches ~2 triangles; plane rejections ~1.7 a call). Kept, harmless.
- b732 `p4_col_uniform` (1): an atomic whose matrix scales unevenly or shears goes to RW whole (no box skip, no subset):
  RW tests the sphere in model space with the radius scaled by one row's length, so world-space culling is exact only
  for uniform scale. Field 28, 9th floor, Junes: 0 such atomics.
- b733 `p4_col_grid_min` (96): the smallest geometry that gets a grid (pokeable; 16 used for the root-cause test).
- b734: the cached box/grid also keys on a fingerprint of the geometry's content (counts, first/last vertex and
  triangle words), and every box and grid is dropped at a scene change (`p4_col_flush`, scene_menu.c observe): a
  geometry freed with its field and another allocated at the same addresses cannot reuse an old grid.

## 6. Grid 2 results

Correctness (`p4_col_cull_check 1`: every subset call compared with RW's full call, triangle by triangle, vertex
pointers in order; the full call is what the game gets):

| Scene | mode | subset calls / 256 frames | diffs |
|---|---|---|---|
| Heaven bridge (b732) | 2 | 4919 | 0 |
| Heaven bridge (b733, min 16) | 2 | 3760 | 0 |
| 9th floor A/B (b733, min 16) | 2 | 1794 / 980 | 0 / 0 |
| Junes (b733, min 16) | 2 | 3092-3264 | 0 |
| Junes (b733, min 16) | 1 | 3264 | 0 (no trees in Junes) |

The box skip (b466) itself: 0 diffs in every arm.

Speed (per running frame): profiled `cwall` + `cfloor` 1.12 -> 0.75 M (sideways), 1.32 -> 0.81 M (bridge); profiled
frame -0.46 / -0.78 M. Unprofiled (b733, floor reloaded before every arm, 4 windows each):

| Route | grid 0 frame ms | grid 2 frame ms |
|---|---|---|
| Heaven sideways | 42.34, 48.35 (avg 45.35) | 42.93, 46.68 (avg 44.81) |
| Heaven bridge | 40.92, 41.36 (avg 41.14) | 39.31, 40.50 (avg 39.91) |
| Junes sideways (min 16) | 39.46, 39.49 | 39.78, 39.38 |

The route-to-route spread (~6 ms between two grid-0 sideways runs) is larger than the gain; the profiled sections are
the reliable measure. Junes: no gain (its pieces are small), so `p4_col_grid_min` stays 96.

Memory: one grid in Heaven field 28 (289 triangles) = 13 KB (heap). Grid build: ~0.3 M cycles once, at the first query
that reaches the atomic (inside `cgrid`).

Remaining cost (grid 2, sideways): `catom` 0.56 M = box 0.1 M, subset selection ~0.15 M (~14 k cycles a call, mostly
memory stall), RW over the subset ~0.12 M (~14 k a call, its fixed setup: matrix inverse and transform), the rest RW
for small pieces. A native RpAtomicForAllIntersections could save at most ~0.3-0.4 M (~1 ms): not pursued (user,
2026-12-05).

## 7. Memory pressure and scene changes (b734)

PENDING

## 8. Decision

PENDING
