# reVC-psp: reference for large-geometry clipping

[reVC-psp](https://github.com/PSPNATIVEPORTS/reVC-psp) is a native PSP port of GTA Vice City. Its renderer is a PSP
back end of librw: [vendor/librw/src/psp/psppipe.cpp](https://github.com/PSPNATIVEPORTS/reVC-psp/blob/HEAD/vendor/librw/src/psp/psppipe.cpp),
[pspdevice.cpp](https://github.com/PSPNATIVEPORTS/reVC-psp/blob/HEAD/vendor/librw/src/psp/pspdevice.cpp),
[rwpsp.h](https://github.com/PSPNATIVEPORTS/reVC-psp/blob/HEAD/vendor/librw/src/psp/rwpsp.h). Read on 2026-11-27 (HEAD
of that day). Use it as a source of algorithms, not as a replacement for this port's RenderWare: P4's game code
relies on RenderWare's own structure layouts, and this port already has what librw's PSP back end has for skinning,
GE list caching, swizzling and direct GE commands.

## What psppipe.cpp does with geometry that crosses the guard band

| Function | What it does |
|---|---|
| `buildChunks` | At instancing (or in `tessTry`): triangles of a non-skinned float geometry (48..30000 triangles, XY extent >= 10) go to an up to 8x8 grid over X and Y (`cell = ext/8`, at least 5 units) by their centroid; a stable counting sort reorders each mesh's triangles by cell (original order inside a cell); each cell keeps the AABB of its triangles (`TessCell`), each mesh its runs (`TessChunk`: first, count, cell). Strips become lists. |
| `clipSetup` | Per atomic: whole-atomic sphere test in view space against the guard band (`clipGuardPx = 1800`, `clip.gx = 1800/(240*px)`) and near (`nearZ * 1.01`); inside or wholly behind near: no clipping. |
| `cellTest` | Per cell box, shared by every mesh of the atomic (`clip.cellRes[64]`, reset per atomic): 0 inside the guard band (drawn as is), 2 behind near or outside the frustum with a 5 % margin (skipped), 1 otherwise. No cache between frames. |
| `drawClipped`, `drawClippedRange`, `clipTriangle`, `clipLerp` | Cell 1 triangles: outcodes (near + four guard sides; the visible sides only to cull), Sutherland-Hodgman, fan; kept triangles drawn indexed, cut ones from a per-frame buffer (`allocFrameMemory`). Contiguous inside runs are merged; class changes flush. |
| `tessTry`, `instanceTessellated`, `emitTriangle` | Longest-edge midpoint splitting of big ground polygons (`tessMaxEdge`, depth <= 10, shared midpoints), under a budget (16000 vertices / 96000 indices; 8000 / 40000 with `PSP_LITE`): too big, the allowed edge grows x1.4, up to 8 tries. Original vertices first, so the original indices stay valid. Runs on the `ground_split` thread (priority 0x30) or, near the camera, synchronously; the split version is used only within `tessNearDist` (12) and only through `drawClipped` ("split triangles cost the GE a lot more"). |
| bake cache (`bakeLookup`, `bakeStore`) | Recorded draws, 4 per header, skipped whenever clipping is active. |

Vertex formats there: float positions and UVs, 8888 colour, s8 normals, 16-bit indices; no CALL lists, no
BBOX/BJUMP. A model that crosses the band is processed in full every frame.

## What this port takes from it, and where

- **Spatial grouping** (`buildChunks`): measured offline against this port's batching in
  [guard_offline.md](guard_offline.md) (b536, encounter 512's recorded camera). The port's own form would be the
  static pack's world packets (`tools/psp_static_pack.py --world`, P4ST_WORLD batches with boxes and prepared GE
  commands), grouped by cell instead of by original order, order kept inside a cell.
- **Whole-atomic sphere test first** (`clipSetup`): the port already does it (`guard_sphere_world`, port/guard.h).
- **Budgeted splitting with growing edge length** (`instanceTessellated`): not yet; only after grouping is measured,
  built offline on the PC rather than on a thread.
- Not taken: float positions, the per-frame recomputation without list caching, runtime splitting on a thread.

The port's draws are blended (every 3D draw in the Heaven and battle GE dumps has blending and alpha test on), so
regrouping triangles inside a mesh is checked for order before it is used: see guard_offline.md.
